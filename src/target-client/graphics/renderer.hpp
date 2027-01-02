#pragma once

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include "core/frame_work_budget.hpp"
#include "exception.hpp"
#include "graphics/command_list.hpp"
#include "graphics/device_context.hpp"
#include "graphics/frame_upload_buffer.hpp"
#include "graphics/gpu_image.hpp"
#include "graphics/gpu_queue.hpp"
#include "graphics/pipeline_simple/pipeline_simple.hpp"
#include "graphics/render_scene.hpp"
#include "graphics/render_view_gpu.hpp"
#include "graphics/rendered_window.hpp"
#include "graphics/shader_manager.hpp"
#include "graphics/vk_obj_raii.hpp"
#include "graphics/vk_util.hpp"
#include "perf/gpu_timestamps.hpp"
#include "perf/zone_marker.hpp"
#include "utils/platform_specific.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fmt/format.h>
#include <limits>
#include <memory>
#include <mutex>
#include <queue>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <glm/ext/matrix_clip_space.hpp>
#include <glm/ext/matrix_float4x4.hpp>
#include <glm/ext/vector_float3.hpp>

namespace graphics {





struct primary_mesh_upload_result {
    render_asset_state state{render_asset_state::missing};
    handle_mesh_asset  mesh;

    auto wz_ready() const noexcept -> bool {
        return state == render_asset_state::ready && mesh.wz_valid();
    }
};

class renderer {
public:
    renderer() = default;
    ~renderer() {
        cleanup();
    }

    renderer(const renderer&)                    = delete;
    auto operator=(const renderer&) -> renderer& = delete;
    renderer(renderer&&)                         = delete;
    auto operator=(renderer&&) -> renderer&      = delete;

    auto initialize(rendered_window&      window,
                    std::filesystem::path shader_directory     = executable_directory() / "shaders",
                    std::uint32_t         max_frames_in_flight = 2) -> void {
        m_p_window             = &window;
        m_shader_directory     = std::move(shader_directory);
        m_max_frames_in_flight = std::max<std::uint32_t>(1, max_frames_in_flight);
        auto& context          = device_context::instance();
        context.initialize(rendered_window::required_instance_extensions());
        window.create_surface();
        context.initialize_device(window.surface());

        {
            // Split render and upload queue handles when the chosen family exposes more than one queue.
            m_render_queue.family = context.queue_family();
            m_render_queue.index  = 0;
            vkGetDeviceQueue(context.device(), m_render_queue.family, m_render_queue.index, &m_render_queue.handle);
            if (!m_render_queue.wz_valid())
                throw engine_exception(engine_error_code::vulkan_call_failed, "vkGetDeviceQueue");

            m_upload_queue.family = context.queue_family();
            m_upload_queue.index  = context.queue_count() > 1 ? 1u : 0u;
            vkGetDeviceQueue(context.device(), m_upload_queue.family, m_upload_queue.index, &m_upload_queue.handle);
            if (!m_upload_queue.wz_valid())
                throw engine_exception(engine_error_code::vulkan_call_failed, "vkGetDeviceQueue");
        }

        // Silently no-ops for the rest of this run if the device/queue can't time anything — see
        // gpu_zone_recorder's own comment.
        m_gpu_zones.initialize(context.physical_device(), context.queue_family(), m_max_frames_in_flight);

        {
            // One dynamic-upload ring per frame-in-flight slot, not a single shared instance —
            // same reasoning as m_v_depth_image/m_v_deferred_view below: this buffer is written by
            // the CPU (UI/DOM quads, see dom_render.hpp) and then read directly by the GPU
            // (pipeline_simple::draw_dynamic binds its offsets with no copy) within a single
            // frame's rendering. A single shared ring, reset to offset 0 on every begin_frame_uploads()
            // call regardless of which frame-in-flight slot is active, would let frame N+1's CPU
            // writes overwrite the same buffer memory frame N's GPU work may still be reading —
            // exactly the hazard every other per-frame resource here is deliberately duplicated to
            // avoid. frame_upload_buffer deletes both its copy and move constructors, so this needs
            // unique_ptr rather than a plain vector<frame_upload_buffer>, same as m_v_deferred_view.
            constexpr VkDeviceSize frame_upload_capacity{4u * 1024u * 1024u};
            m_v_frame_uploads.reserve(m_max_frames_in_flight);
            for (std::uint32_t i = 0; i < m_max_frames_in_flight; ++i) {
                auto& uploads = m_v_frame_uploads.emplace_back(std::make_unique<frame_upload_buffer>());
                uploads->create(frame_upload_capacity);
            }
        }

        create_swapchain();

        {
            // Load shader modules and build the initial pipeline objects against current view formats.
            m_shader_manager.initialize();
            m_simple_pipeline.initialize(m_shader_manager, m_shader_directory, window.format(), k_depth_format);
            m_primary_pipeline.initialize(
                m_shader_manager,
                m_shader_directory,
                m_v_deferred_view[0]->formats(),
                window.format(),
                m_max_frames_in_flight);
        }

        {
            // One command list, in-flight fence, and image-available semaphore per
            // frame-in-flight slot — each slot's resources are only ever touched by that slot's
            // own draw_frame iteration, m_max_frames_in_flight apart.
            const VkDevice device = context.device();
            m_v_command_lists.reserve(m_max_frames_in_flight);
            m_v_frame_finished.reserve(m_max_frames_in_flight);
            m_v_image_available.reserve(m_max_frames_in_flight);
            for (std::uint32_t i = 0; i < m_max_frames_in_flight; ++i) {
                m_v_command_lists.push_back(m_command_lists.create(m_render_queue.family));

                const VkSemaphoreCreateInfo semaphore_info{
                    .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
                };
                auto& image_available = m_v_image_available.emplace_back();
                throw_if_vk_fail(vkCreateSemaphore(device, &semaphore_info, nullptr, image_available.put(device)), "vkCreateSemaphore");

                // Signaled at creation so the first m_max_frames_in_flight draw_frame calls don't
                // block waiting on a fence that was never submitted.
                const VkFenceCreateInfo fence_info{
                    .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,
                    .flags = VK_FENCE_CREATE_SIGNALED_BIT,
                };
                auto& frame_finished = m_v_frame_finished.emplace_back();
                throw_if_vk_fail(vkCreateFence(device, &fence_info, nullptr, frame_finished.put(device)), "vkCreateFence");
            }
            m_v_frame_submission_serial.assign(m_max_frames_in_flight, 0);
        }

        {
            std::scoped_lock lock{m_primary_mesh_upload_mutex};
            m_wz_accepting_primary_mesh_uploads = true;
        }

        fmt::print("RetroDrive Vulkan 1.4 renderer started on {}\n", device_context::instance().device_name());
    }

    auto wz_should_close() const noexcept -> bool {
        return !m_p_window || m_p_window->wz_should_close();
    }

    auto wait_idle() -> void {
        device_context::instance().wait_idle();
        drain_cancelled_primary_mesh_uploads();
        mark_all_submissions_complete();
    }

    auto extent() const noexcept -> VkExtent2D {
        return m_p_window ? m_p_window->extent() : VkExtent2D{};
    }

    auto upload_simple_mesh_blocking(std::span<const rendered_object_simple_vertex> vertices,
                                     std::span<const std::uint32_t>                 indices = {}) -> handle_mesh_asset {
        return m_simple_pipeline.upload_mesh_blocking(vertices, indices);
    }

    auto upload_simple_texture_blocking(std::uint32_t              width,
                                        std::uint32_t              height,
                                        std::span<const std::byte> rgba,
                                        VkFilter                   filter = VK_FILTER_LINEAR) -> handle_bindless_texture {
        return m_simple_pipeline.upload_texture_blocking(width, height, rgba, m_upload_queue, filter);
    }

    auto upload_primary_mesh_blocking(std::span<const primary_meshing_simple_vertex> vertices,
                                      std::span<const std::uint32_t>                 indices               = {},
                                      std::span<const handle_primary_pbr_material>   material_dependencies = {}) -> handle_mesh_asset {
        return m_primary_pipeline.upload_mesh_blocking(vertices, indices, material_dependencies);
    }

    // Thread-safe producer API: takes ownership of CPU mesh arrays and uploads them on future
    // render ticks in priority order. Larger priority values run first; equal priorities retain
    // FIFO order. Vulkan work remains render-thread-only. An invalid ticket means the renderer is
    // shutting down or admitting the arrays would exceed the configured CPU backlog limit.
    auto queue_primary_mesh_upload(std::vector<primary_meshing_simple_vertex> vertices,
                                   std::vector<std::uint32_t>                 indices               = {},
                                   std::vector<handle_primary_pbr_material>   material_dependencies = {},
                                   std::int32_t                               priority              = 0) -> async_upload_ticket {
        if (validate_primary_mesh_cpu(vertices, indices, material_dependencies) != primary_mesh_validation_error::none)
            throw engine_exception(engine_error_code::vulkan_call_failed, "renderer::queue_primary_mesh_upload");

        const std::size_t vertex_bytes     = vertices.size() * sizeof(primary_meshing_simple_vertex);
        const std::size_t index_bytes      = indices.size() * sizeof(std::uint32_t);
        const std::size_t dependency_bytes = material_dependencies.size() * sizeof(handle_primary_pbr_material);
        if (vertex_bytes > std::numeric_limits<std::size_t>::max() - index_bytes ||
            vertex_bytes + index_bytes > std::numeric_limits<std::size_t>::max() - dependency_bytes)
            throw engine_exception(engine_error_code::vulkan_call_failed, "renderer::queue_primary_mesh_upload");
        const std::size_t upload_byte_size = vertex_bytes + index_bytes + dependency_bytes;

        const std::size_t queued_vertex_bytes     = vertices.capacity() * sizeof(primary_meshing_simple_vertex);
        const std::size_t queued_index_bytes      = indices.capacity() * sizeof(std::uint32_t);
        const std::size_t queued_dependency_bytes = material_dependencies.capacity() * sizeof(handle_primary_pbr_material);
        if (queued_vertex_bytes > std::numeric_limits<std::size_t>::max() - queued_index_bytes ||
            queued_vertex_bytes + queued_index_bytes > std::numeric_limits<std::size_t>::max() - queued_dependency_bytes)
            return {};
        const std::size_t queued_byte_size = queued_vertex_bytes + queued_index_bytes + queued_dependency_bytes;

        std::scoped_lock lock{m_primary_mesh_upload_mutex};
        if (!m_wz_accepting_primary_mesh_uploads || queued_byte_size > m_primary_mesh_upload_backlog_limit ||
            m_primary_mesh_queued_bytes > m_primary_mesh_upload_backlog_limit - queued_byte_size)
            return {};

        const async_upload_ticket ticket = next_primary_mesh_upload_ticket_locked();
        const auto [record, wz_inserted] = m_primary_mesh_uploads.emplace(
            ticket.value,
            primary_mesh_upload_record{
                .vertices              = std::move(vertices),
                .indices               = std::move(indices),
                .material_dependencies = std::move(material_dependencies),
                .upload_byte_size      = upload_byte_size,
                .queued_byte_size      = queued_byte_size,
                .state                 = render_asset_state::queued,
            });
        if (!wz_inserted)
            return {};
        try {
            m_primary_mesh_upload_queue.push({.priority = priority, .enqueue_order = ticket.value, .ticket = ticket});
        } catch (...) {
            m_primary_mesh_uploads.erase(record);
            throw;
        }
        m_primary_mesh_queued_bytes += queued_byte_size;
        return ticket;
    }

    // Compatibility overload for the original (vertices, indices, priority) call shape.
    auto queue_primary_mesh_upload(std::vector<primary_meshing_simple_vertex> vertices,
                                   std::vector<std::uint32_t>                 indices,
                                   std::int32_t                               priority) -> async_upload_ticket {
        return queue_primary_mesh_upload(std::move(vertices), std::move(indices), {}, priority);
    }

    // Polling does not transfer the resulting mesh. Once ready, take_primary_mesh_upload_result()
    // removes the ticket record and transfers handle ownership to the caller, which must later
    // pass the handle to destroy_primary_mesh(). An unknown/cancelled/taken ticket reports missing.
    auto poll_primary_mesh_upload(async_upload_ticket ticket) const -> primary_mesh_upload_result {
        std::scoped_lock lock{m_primary_mesh_upload_mutex};
        const auto       found = m_primary_mesh_uploads.find(ticket.value);
        if (!ticket || found == m_primary_mesh_uploads.end() || found->second.wz_cancel_requested)
            return {};

        return {.state = found->second.state, .mesh = found->second.mesh};
    }

    auto take_primary_mesh_upload_result(async_upload_ticket ticket) -> primary_mesh_upload_result {
        std::scoped_lock lock{m_primary_mesh_upload_mutex};
        const auto       found = m_primary_mesh_uploads.find(ticket.value);
        if (!ticket || found == m_primary_mesh_uploads.end() || found->second.wz_cancel_requested)
            return {};

        const primary_mesh_upload_result result{.state = found->second.state, .mesh = found->second.mesh};
        if (result.state == render_asset_state::ready || result.state == render_asset_state::failed)
            m_primary_mesh_uploads.erase(found);
        return result;
    }

    // Safe from worker threads. Queued arrays are released immediately; uploading/ready tickets
    // are marked and their GPU handles are retired later by the render thread.
    auto cancel_primary_mesh_upload(async_upload_ticket ticket) -> bool {
        std::scoped_lock lock{m_primary_mesh_upload_mutex};
        const auto       found = m_primary_mesh_uploads.find(ticket.value);
        if (!ticket || found == m_primary_mesh_uploads.end() || found->second.wz_cancel_requested)
            return false;

        if (found->second.state == render_asset_state::queued) {
            m_primary_mesh_queued_bytes -= found->second.queued_byte_size;
            m_primary_mesh_uploads.erase(found);
            ++m_primary_mesh_stale_queue_entries;
            compact_primary_mesh_upload_queue_locked();
        } else if (found->second.state == render_asset_state::failed) {
            m_primary_mesh_uploads.erase(found);
        } else {
            found->second.wz_cancel_requested = true;
        }
        return true;
    }

    auto set_primary_mesh_upload_budget(std::size_t bytes_per_frame) -> void {
        std::scoped_lock lock{m_primary_mesh_upload_mutex};
        m_primary_mesh_upload_budget = bytes_per_frame;
    }

    auto primary_mesh_upload_budget() const -> std::size_t {
        std::scoped_lock lock{m_primary_mesh_upload_mutex};
        return m_primary_mesh_upload_budget;
    }

    auto set_primary_mesh_upload_time_budget(std::chrono::microseconds time) -> void {
        std::scoped_lock lock{m_primary_mesh_upload_mutex};
        m_primary_mesh_upload_time_budget = time;
    }
    auto primary_mesh_upload_time_budget() const -> std::chrono::microseconds {
        std::scoped_lock lock{m_primary_mesh_upload_mutex};
        return m_primary_mesh_upload_time_budget;
    }

    auto set_primary_mesh_upload_backlog_limit(std::size_t bytes) -> void {
        std::scoped_lock lock{m_primary_mesh_upload_mutex};
        m_primary_mesh_upload_backlog_limit = bytes;
    }

    auto primary_mesh_upload_backlog_limit() const -> std::size_t {
        std::scoped_lock lock{m_primary_mesh_upload_mutex};
        return m_primary_mesh_upload_backlog_limit;
    }

    auto primary_mesh_queued_bytes() const -> std::size_t {
        std::scoped_lock lock{m_primary_mesh_upload_mutex};
        return m_primary_mesh_queued_bytes;
    }

    // Render-thread only. Stops future command buffers from recording this mesh immediately, then
    // defers actual GPU buffer destruction until a waited frame fence proves its last possible use
    // has completed. Worker threads cancel an upload ticket instead of calling this directly.
    auto destroy_primary_mesh(handle_mesh_asset handle) -> bool {
        // Allocate the retirement record before changing pipeline state: an allocation failure
        // then leaves the still-valid mesh untouched rather than permanently non-drawable.
        m_primary_mesh_retirements.push_back({.mesh = handle, .last_use_submission = m_last_submitted_serial});
        if (!m_primary_pipeline.begin_mesh_retirement(handle)) {
            m_primary_mesh_retirements.pop_back();
            return false;
        }
        return true;
    }

    auto upload_primary_material_blocking(std::span<const texture_rgba8_desc> base_color_mips,
                                          std::span<const texture_rgba8_desc> normal_mips,
                                          std::span<const texture_rgba8_desc> metallic_roughness_mips,
                                          primary_pbr_material_factors        factors = {}) -> handle_primary_pbr_material {
        return m_primary_pipeline.upload_material_blocking(base_color_mips, normal_mips, metallic_roughness_mips, factors, m_upload_queue);
    }

    // Resets this frame-in-flight slot's dynamic-upload ring and returns it so the caller can
    // write this frame's dynamic content (e.g. UI/DOM quads) into it *before* calling
    // render_submit() — render_submit() itself no longer resets the ring, since anything written
    // into it has to land before record_commands() runs. Indexed by m_current_frame_in_flight,
    // which draw_frame() only advances at the very end of its call, so this always resets the
    // same slot record_commands()/draw_frame() are about to use this frame. Wait for that slot's
    // fence BEFORE returning writable memory: draw_frame() runs after UI writes and is too late
    // to protect them from the previous submission. Must be called at most once per
    // frame, before render_submit(); the renderer catches a missed call rather than silently
    // recording whatever was left over from last frame.
    auto begin_frame_uploads(VkDeviceSize required_capacity = 0) -> frame_upload_ring& {
        const VkDevice device         = device_context::instance().device();
        const VkFence  frame_finished = m_v_frame_finished[m_current_frame_in_flight].get();
        {
            perf_zone_cpu wait_zone("frame_fence_wait", std::source_location::current(), {}, zone_kind::cpu_wait);
            throw_if_vk_fail(vkWaitForFences(device, 1, &frame_finished, VK_TRUE, UINT64_MAX), "vkWaitForFences");
        }
        m_wz_frame_uploads_begun = true;
        return m_v_frame_uploads[m_current_frame_in_flight]->begin_frame(required_capacity);
    }

    // Waits until this frame slot is free and a swapchain image is ready. False when the swapchain
    // had to be rebuilt or the window has no area; try again later.
    auto acquire_swapchain_image() -> bool {
        if (m_wz_image_acquired)
            return true;
        const VkDevice device         = device_context::instance().device();
        const VkFence  frame_finished = m_v_frame_finished[m_current_frame_in_flight].get();
        {
            perf_zone_cpu wait_zone("frame_fence_wait", std::source_location::current(), {}, zone_kind::cpu_wait);
            throw_if_vk_fail(vkWaitForFences(device, 1, &frame_finished, VK_TRUE, UINT64_MAX), "vkWaitForFences");
        }
        const VkSemaphore image_available = m_v_image_available[m_current_frame_in_flight].get();
        VkResult          result;
        {
            perf_zone_cpu wait_zone("swapchain_acquire", std::source_location::current(), {}, zone_kind::cpu_wait);
            result = vkAcquireNextImageKHR(device, window().swapchain(), UINT64_MAX, image_available, VK_NULL_HANDLE, &m_acquired_image_index);
        }
        if (result == VK_ERROR_OUT_OF_DATE_KHR) {
            recreate_swapchain();
            return false;
        }
        if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR)
            throw_if_vk_fail(result, "vkAcquireNextImageKHR");
        m_acquire_result    = result;
        m_wz_image_acquired = true;
        return true;
    }

    // Hands an acquired image back unused by consuming its semaphore, so none is left pending at
    // shutdown.
    auto release_swapchain_image() -> void {
        if (!std::exchange(m_wz_image_acquired, false))
            return;
        const VkFence              frame_finished  = m_v_frame_finished[m_current_frame_in_flight].get();
        const VkSemaphore          image_available = m_v_image_available[m_current_frame_in_flight].get();
        const VkPipelineStageFlags wait_stage{VK_PIPELINE_STAGE_ALL_COMMANDS_BIT};
        const VkSubmitInfo         submit_info{
            .sType              = VK_STRUCTURE_TYPE_SUBMIT_INFO,
            .waitSemaphoreCount = 1,
            .pWaitSemaphores    = &image_available,
            .pWaitDstStageMask  = &wait_stage,
        };
        throw_if_vk_fail(vkResetFences(device_context::instance().device(), 1, &frame_finished), "vkResetFences");
        throw_if_vk_fail(vkQueueSubmit(m_render_queue.handle, 1, &submit_info, frame_finished), "vkQueueSubmit");
    }

    // A submission consumes one upload slot and returns its queue serial, or zero when skipped.
    auto render_submit(const render_submit_desc& submit) -> std::uint64_t {
        if (!submit.p_scene)
            return 0;

        const bool offscreen = submit.p_view || submit.color_target || submit.depth_target;
        if (offscreen)
            validate_offscreen_targets(submit);

        if (!m_wz_frame_uploads_begun)
            throw engine_exception(engine_error_code::vulkan_call_failed, "renderer::render_submit called without begin_frame_uploads first");
        m_wz_frame_uploads_begun = false;
        return draw_frame(submit, offscreen);
    }

    // The caller keeps offscreen resources alive until their last submission completes.
    auto wait_for_submission(std::uint64_t serial) -> void {
        if (serial <= m_completed_submission_serial)
            return;
        for (std::size_t slot = 0; slot < m_v_frame_submission_serial.size(); ++slot) {
            if (m_v_frame_submission_serial[slot] != serial)
                continue;
            const VkFence fence = m_v_frame_finished[slot].get();
            throw_if_vk_fail(vkWaitForFences(device_context::instance().device(), 1, &fence, VK_TRUE, UINT64_MAX), "vkWaitForFences");
            m_completed_submission_serial = serial;
            return;
        }
        throw std::invalid_argument("unknown graphics submission");
    }

private:
    static constexpr VkFormat    k_depth_format                       = VK_FORMAT_D32_SFLOAT;
    static constexpr std::size_t k_default_primary_mesh_upload_budget = 8u * 1024u * 1024u;
    static constexpr std::size_t k_default_primary_mesh_backlog_limit = 256u * 1024u * 1024u;

    struct primary_mesh_upload_record {
        std::vector<primary_meshing_simple_vertex> vertices;
        std::vector<std::uint32_t>                 indices;
        std::vector<handle_primary_pbr_material>   material_dependencies;
        std::size_t                                upload_byte_size{0};
        std::size_t                                queued_byte_size{0};
        render_asset_state                         state{render_asset_state::missing};
        handle_mesh_asset                          mesh;
        bool                                       wz_cancel_requested{false};
    };

    struct primary_mesh_upload_work {
        async_upload_ticket                        ticket;
        std::vector<primary_meshing_simple_vertex> vertices;
        std::vector<std::uint32_t>                 indices;
        std::vector<handle_primary_pbr_material>   material_dependencies;
        std::size_t                                upload_byte_size{0};
    };

    struct primary_mesh_upload_queue_entry {
        std::int32_t        priority{0};
        std::uint64_t       enqueue_order{0};
        async_upload_ticket ticket;
    };

    struct primary_mesh_upload_queue_compare {
        auto operator()(const primary_mesh_upload_queue_entry& lhs, const primary_mesh_upload_queue_entry& rhs) const noexcept -> bool {
            if (lhs.priority != rhs.priority)
                return lhs.priority < rhs.priority;
            return lhs.enqueue_order > rhs.enqueue_order;
        }
    };

    struct primary_mesh_retirement {
        handle_mesh_asset mesh;
        std::uint64_t     last_use_submission{0};
    };

    rendered_window* m_p_window{nullptr};

    // One depth target and one deferred-pass G-buffer view per frame-in-flight slot (size
    // m_max_frames_in_flight) — see the comment in create_swapchain() for why these can't be
    // shared across overlapping frames.
    std::vector<gpu_image>                        m_v_depth_image;
    // unique_ptr because gpu_render_view deletes both its copy and move constructors.
    std::vector<std::unique_ptr<gpu_render_view>> m_v_deferred_view;

    std::vector<vk_semaphore> m_v_render_finished; // per swapchain image, not per frame-in-flight slot

    shader_manager    m_shader_manager;
    pipeline_simple   m_simple_pipeline;
    pipeline_primary  m_primary_pipeline;
    command_list_pool m_command_lists;

    // Per-frame-in-flight slot (size m_max_frames_in_flight); indexed by m_current_frame_in_flight.
    std::vector<handle_command_list> m_v_command_lists;
    std::vector<vk_semaphore>        m_v_image_available;
    std::vector<vk_fence>            m_v_frame_finished;
    // Submission serial last associated with each frame-in-flight fence. Zero means that slot's
    // signaled-at-creation fence (or an already-consumed completion) has no outstanding work.
    std::vector<std::uint64_t>       m_v_frame_submission_serial;
    std::uint32_t                    m_max_frames_in_flight{1};
    std::uint32_t                    m_current_frame_in_flight{0};
    std::uint64_t                    m_last_submitted_serial{0};
    std::uint64_t                    m_completed_submission_serial{0};

    mutable std::mutex m_primary_mesh_upload_mutex;
    std::priority_queue<primary_mesh_upload_queue_entry,
                        std::vector<primary_mesh_upload_queue_entry>,
                        primary_mesh_upload_queue_compare>
                                                                  m_primary_mesh_upload_queue;
    std::unordered_map<std::uint64_t, primary_mesh_upload_record> m_primary_mesh_uploads;
    std::vector<primary_mesh_retirement>                          m_primary_mesh_retirements;
    std::uint64_t                                                 m_next_primary_mesh_upload_ticket{1};
    std::size_t                                                   m_primary_mesh_upload_budget{k_default_primary_mesh_upload_budget};
    std::chrono::microseconds                                     m_primary_mesh_upload_time_budget{1000};
    std::size_t                                                   m_primary_mesh_upload_backlog_limit{k_default_primary_mesh_backlog_limit};
    std::size_t                                                   m_primary_mesh_queued_bytes{0};
    std::size_t                                                   m_primary_mesh_stale_queue_entries{0};
    bool                                                          m_wz_accepting_primary_mesh_uploads{false};

    gpu_queue                                         m_render_queue;
    gpu_queue                                         m_upload_queue;
    // Per-frame-in-flight slot, size m_max_frames_in_flight — see the comment where this is
    // populated in initialize() for why a single shared instance isn't safe here.
    std::vector<std::unique_ptr<frame_upload_buffer>> m_v_frame_uploads;
    gpu_zone_recorder                                 m_gpu_zones;
    std::filesystem::path                             m_shader_directory;
    bool                                              m_wz_frame_uploads_begun{false};
    bool                                              m_wz_image_acquired{false};
    std::uint32_t                                     m_acquired_image_index{0};
    VkResult                                          m_acquire_result{VK_SUCCESS};

    auto window() noexcept -> rendered_window& {
        return *m_p_window;
    }

    auto window() const noexcept -> const rendered_window& {
        return *m_p_window;
    }

    // Caller holds m_primary_mesh_upload_mutex.
    auto next_primary_mesh_upload_ticket_locked() noexcept -> async_upload_ticket {
        for (;;) {
            const std::uint64_t value = m_next_primary_mesh_upload_ticket++;
            if (m_next_primary_mesh_upload_ticket == 0)
                m_next_primary_mesh_upload_ticket = 1;
            if (value != 0 && !m_primary_mesh_uploads.contains(value))
                return {.value = value};
        }
    }

    // Canceled queued work leaves a tiny key in std::priority_queue, which has no arbitrary erase.
    // Rebuild only when tombstones materially outnumber useful records so cancel-heavy workloads
    // churn stays metadata-bounded without paying O(n) for every cancellation.
    auto compact_primary_mesh_upload_queue_locked() -> void {
        constexpr std::size_t slack{64};
        if (m_primary_mesh_stale_queue_entries <= m_primary_mesh_uploads.size() + slack)
            return;

        auto                                  source = m_primary_mesh_upload_queue;
        decltype(m_primary_mesh_upload_queue) compacted;
        while (!source.empty()) {
            const primary_mesh_upload_queue_entry entry = source.top();
            source.pop();
            const auto found = m_primary_mesh_uploads.find(entry.ticket.value);
            if (found != m_primary_mesh_uploads.end() && found->second.state == render_asset_state::queued)
                compacted.push(entry);
        }
        m_primary_mesh_upload_queue        = std::move(compacted);
        m_primary_mesh_stale_queue_entries = 0;
    }

    // Render-thread only. A worker cancellation never calls into the pipeline; it merely marks a
    // record, and this drain performs the actual serial-tracked retirement.
    auto drain_cancelled_primary_mesh_uploads() -> void {
        for (;;) {
            async_upload_ticket ticket;
            handle_mesh_asset   mesh;
            {
                std::scoped_lock lock{m_primary_mesh_upload_mutex};
                const auto       found = std::find_if(m_primary_mesh_uploads.begin(), m_primary_mesh_uploads.end(), [](const auto& item) {
                    return item.second.wz_cancel_requested && item.second.state == render_asset_state::ready;
                });
                if (found == m_primary_mesh_uploads.end())
                    return;
                ticket = {.value = found->first};
                mesh   = found->second.mesh;
            }

            // Allocate/mark retirement before erasing the only record that owns this result. If
            // allocation fails, the record remains hidden-but-live and a later frame can retry.
            const bool       wz_retired = destroy_primary_mesh(mesh);
            std::scoped_lock lock{m_primary_mesh_upload_mutex};
            const auto       found = m_primary_mesh_uploads.find(ticket.value);
            if (found != m_primary_mesh_uploads.end() && found->second.wz_cancel_requested && found->second.mesh == mesh &&
                found->second.state == render_asset_state::ready && wz_retired)
                m_primary_mesh_uploads.erase(found);
            else if (!wz_retired)
                return;
        }
    }

    auto process_primary_mesh_uploads() -> void {
        perf_zone_cpu             zone("mesh_upload_processing");
        std::size_t               upload_budget{0};
        std::chrono::microseconds time_budget;
        {
            std::scoped_lock lock{m_primary_mesh_upload_mutex};
            upload_budget = m_primary_mesh_upload_budget;
            time_budget   = m_primary_mesh_upload_time_budget;
        }
        if (upload_budget == 0 || time_budget <= std::chrono::microseconds::zero())
            return;

        const frame_work_budget deadline(time_budget);
        std::size_t             used_budget{0};
        bool                    wz_processed_any{false};
        for (;;) {
            if (wz_processed_any && deadline.wz_expired())
                break;
            primary_mesh_upload_work work;
            {
                std::scoped_lock lock{m_primary_mesh_upload_mutex};
                while (!m_primary_mesh_upload_queue.empty()) {
                    const primary_mesh_upload_queue_entry& entry = m_primary_mesh_upload_queue.top();
                    const auto                             found = m_primary_mesh_uploads.find(entry.ticket.value);
                    if (found != m_primary_mesh_uploads.end() && found->second.state == render_asset_state::queued)
                        break;
                    m_primary_mesh_upload_queue.pop();
                    if (m_primary_mesh_stale_queue_entries != 0)
                        --m_primary_mesh_stale_queue_entries;
                }
                if (m_primary_mesh_upload_queue.empty())
                    break;

                const primary_mesh_upload_queue_entry entry  = m_primary_mesh_upload_queue.top();
                auto                                  found  = m_primary_mesh_uploads.find(entry.ticket.value);
                primary_mesh_upload_record&           upload = found->second;
                if (wz_processed_any && (used_budget >= upload_budget || upload.upload_byte_size > upload_budget - used_budget))
                    break;

                m_primary_mesh_upload_queue.pop();
                upload.state                 = render_asset_state::uploading;
                m_primary_mesh_queued_bytes -= upload.queued_byte_size;
                work                         = {
                    .ticket                = entry.ticket,
                    .vertices              = std::move(upload.vertices),
                    .indices               = std::move(upload.indices),
                    .material_dependencies = std::move(upload.material_dependencies),
                    .upload_byte_size      = upload.upload_byte_size,
                };
            }

            handle_mesh_asset  mesh;
            render_asset_state terminal_state{render_asset_state::failed};
            try {
                mesh           = m_primary_pipeline.upload_mesh_blocking(work.vertices, work.indices, work.material_dependencies);
                terminal_state = render_asset_state::ready;
            } catch (...) {
                // Async callers cannot observe an exception thrown inside a later render tick;
                // preserve it as a terminal state and let them regenerate or shed the chunk.
            }

            {
                std::scoped_lock lock{m_primary_mesh_upload_mutex};
                const auto       found = m_primary_mesh_uploads.find(work.ticket.value);
                if (found != m_primary_mesh_uploads.end()) {
                    found->second.mesh  = mesh;
                    found->second.state = terminal_state;
                    if (terminal_state == render_asset_state::failed && found->second.wz_cancel_requested)
                        m_primary_mesh_uploads.erase(found);
                }
            }

            if (work.upload_byte_size > std::numeric_limits<std::size_t>::max() - used_budget)
                used_budget = std::numeric_limits<std::size_t>::max();
            else
                used_budget += work.upload_byte_size;
            wz_processed_any = true;
        }
    }

    auto flush_primary_mesh_retirements() noexcept -> void {
        std::erase_if(m_primary_mesh_retirements, [this](const primary_mesh_retirement& retirement) {
            if (retirement.last_use_submission > m_completed_submission_serial)
                return false;
            m_primary_pipeline.destroy_retired_mesh(retirement.mesh);
            return true;
        });
    }

    auto mark_all_submissions_complete() noexcept -> void {
        m_completed_submission_serial = m_last_submitted_serial;
        std::fill(m_v_frame_submission_serial.begin(), m_v_frame_submission_serial.end(), 0);
        flush_primary_mesh_retirements();
    }

    auto create_swapchain() -> void {
        window().create_swapchain();
        {
            // One depth target and one deferred-pass G-buffer view per frame-in-flight slot —
            // both are written then read within a single frame's rendering, so sharing one
            // instance across overlapping frames would let frame N's writes race frame N-1's
            // still-in-flight reads/writes of the same images.
            m_v_depth_image.clear();
            m_v_deferred_view.clear();
            m_v_depth_image.reserve(m_max_frames_in_flight);
            m_v_deferred_view.reserve(m_max_frames_in_flight);
            for (std::uint32_t i = 0; i < m_max_frames_in_flight; ++i) {
                m_v_depth_image.push_back(gpu_image::create_2d(
                    window().extent(),
                    k_depth_format,
                    VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                    VK_IMAGE_ASPECT_DEPTH_BIT));
                m_v_deferred_view.push_back(std::make_unique<gpu_render_view>());
                m_v_deferred_view.back()->create(window().extent());
            }
        }
        m_v_render_finished.reserve(window().image_count());

        const VkDevice device = device_context::instance().device();
        for (std::size_t index = 0; index < window().image_count(); ++index) {
            const VkSemaphoreCreateInfo semaphore_info{
                .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
            };
            auto& semaphore = m_v_render_finished.emplace_back();
            throw_if_vk_fail(vkCreateSemaphore(device, &semaphore_info, nullptr, semaphore.put(device)), "vkCreateSemaphore");
        }
    }

    auto validate_offscreen_targets(const render_submit_desc& submit) const -> void {
        const auto* view  = submit.p_view;
        const auto* color = submit.color_target;
        const auto* depth = submit.depth_target;
        if (!view || !color || !depth)
            throw std::invalid_argument("offscreen rendering requires a view, color target and UI depth target");

        const auto extent       = view->extent();
        const auto valid_target = [extent](const gpu_image& image, VkFormat format, VkImageAspectFlags aspect, VkImageUsageFlags usage) {
            const auto& meta = image.metadata();
            return image.handle() && image.view() && meta.format == format && meta.aspect_mask == aspect &&
                   meta.extent.width == extent.width && meta.extent.height == extent.height &&
                   meta.mip_levels == 1 && meta.array_layers == 1 && (meta.usage & usage) == usage;
        };
        if (!extent.width || !extent.height || view->formats() != m_v_deferred_view.front()->formats() ||
            !valid_target(*color, window().format(), VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT) ||
            !valid_target(*depth, k_depth_format, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) ||
            color->handle() == depth->handle())
            throw std::invalid_argument("offscreen targets require the active pipeline formats, compatible usage and matching extents");
    }

    static auto image_dependency(VkCommandBuffer command_buffer, gpu_image& image, VkImageLayout layout, VkPipelineStageFlags source_stages, VkAccessFlags source_access, VkPipelineStageFlags destination_stages, VkAccessFlags destination_access) -> void {
        const auto&                meta = image.metadata();
        const VkImageMemoryBarrier barrier{
            .sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask       = source_access,
            .dstAccessMask       = destination_access,
            .oldLayout           = image.get_layout(),
            .newLayout           = layout,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image               = image.handle(),
            .subresourceRange    = {.aspectMask = meta.aspect_mask, .levelCount = meta.mip_levels, .layerCount = meta.array_layers},
        };
        vkCmdPipelineBarrier(command_buffer, source_stages, destination_stages, 0, 0, nullptr, 0, nullptr, 1, &barrier);
        image.set_layout(layout);
    }

    auto record_commands(uint32_t frame_in_flight_index, const render_submit_desc& submit, gpu_render_view& view, gpu_image& target_image, gpu_image& depth_image, bool offscreen) -> void {
        perf_zone_cpu cpu_zone("record_commands");
        const auto&   scene          = *submit.p_scene;
        const auto&   image_metadata = target_image.metadata();
        const auto    command_buffer = m_v_command_lists[frame_in_flight_index]->get();

        const VkCommandBufferBeginInfo begin_info{
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
            .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
        };
        throw_if_vk_fail(vkBeginCommandBuffer(command_buffer, &begin_info), "vkBeginCommandBuffer");

        m_gpu_zones.reset(command_buffer, frame_in_flight_index);
        m_gpu_zones.write_begin(command_buffer, frame_in_flight_index, gpu_zone_id::frame);

        image_dependency(command_buffer, target_image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, offscreen ? VK_PIPELINE_STAGE_ALL_COMMANDS_BIT : VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, offscreen && target_image.get_layout() != VK_IMAGE_LAYOUT_UNDEFINED ? VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT : 0, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
        const bool primary_rendered = m_primary_pipeline.render_deferred(
            command_buffer,
            frame_in_flight_index,
            scene.primary_objects(),
            submit.render_origin_world,
            submit.render_to_clip,
            submit.camera_render_position,
            submit.lighting,
            submit.fog,
            submit.camera_near_z,
            submit.camera_far_z,
            view,
            target_image,
            m_gpu_zones);

        m_gpu_zones.write_begin(command_buffer, frame_in_flight_index, gpu_zone_id::swapchain_pass);
        if (offscreen || !scene.simple_objects().empty() || !scene.dynamic_simple_draws().empty() || !primary_rendered) {
            if (primary_rendered)
                image_dependency(command_buffer, target_image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);

            constexpr auto depth_stages = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
            image_dependency(command_buffer, depth_image, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, depth_image.get_layout() == VK_IMAGE_LAYOUT_UNDEFINED ? 0 : VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, depth_stages, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);

            const VkClearValue clear_color{
                .color = {{submit.fog.color.r, submit.fog.color.g, submit.fog.color.b, submit.fog.color.a}},
            };
            const VkRenderingAttachmentInfo color_attachment{
                .sType       = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                .imageView   = target_image.view(),
                .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                .loadOp      = primary_rendered ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR,
                .storeOp     = VK_ATTACHMENT_STORE_OP_STORE,
                .clearValue  = clear_color,
            };
            // 1.0f is the farthest value screen_to_clip's Z range below can produce (see its own
            // comment) — clearing to it means any real UI quad's depth, always < 1.0f as long as
            // its dom_tree depth/offset stays within that range, passes the VK_COMPARE_OP_LESS
            // test pipeline_simple now uses on its first write.
            const VkClearValue clear_depth{
                .depthStencil = {.depth = 1.0f, .stencil = 0},
            };
            const VkRenderingAttachmentInfo depth_attachment{
                .sType       = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                .imageView   = depth_image.view(),
                .imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
                .loadOp      = VK_ATTACHMENT_LOAD_OP_CLEAR,
                .storeOp     = offscreen ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE,
                .clearValue  = clear_depth,
            };

            const VkRect2D render_area{
                .offset = {.x = 0, .y = 0},
                .extent = image_metadata.extent,
            };
            const VkRenderingInfo rendering_info{
                .sType                = VK_STRUCTURE_TYPE_RENDERING_INFO,
                .renderArea           = render_area,
                .layerCount           = 1,
                .colorAttachmentCount = 1,
                .pColorAttachments    = &color_attachment,
                .pDepthAttachment     = &depth_attachment,
            };
            vkCmdBeginRendering(command_buffer, &rendering_info);

            const VkViewport viewport{
                .x        = 0.0f,
                .y        = static_cast<float>(image_metadata.extent.height),
                .width    = static_cast<float>(image_metadata.extent.width),
                .height   = -static_cast<float>(image_metadata.extent.height),
                .minDepth = 0.0f,
                .maxDepth = 1.0f,
            };
            const VkRect2D scissor = render_area;
            vkCmdSetViewport(command_buffer, 0, 1, &viewport);
            vkCmdSetScissor(command_buffer, 0, 1, &scissor);

            // Screen-space UI, not the 3D scene: orthographic projection straight from screen
            // pixel coordinates (origin top-left, +X right, +Y down) to clip space, independent
            // of the 3D camera's render_to_clip. Matches this renderer's negative-viewport-height
            // convention (see the VkViewport above) — swapping the bottom/top arguments here is
            // what makes pixel y=0 land at the top of the screen rather than the bottom.
            //
            // Z range: verified against GLM's actual orthoRH_ZO source (glm::ortho resolves to it
            // here — GLM_FORCE_DEPTH_ZERO_TO_ONE is defined, GLM_FORCE_LEFT_HANDED isn't), which
            // maps vertex Z == k_ui_depth_near to NDC depth 1.0 (farthest) and vertex Z ==
            // k_ui_depth_far to NDC depth 0.0 (nearest) — i.e. within this range, a *larger*
            // vertex Z lands *nearer*. dom_render writes each quad's vertex Z from the node's
            // dom_node::computed_depth (tree depth + style.depth_offset, uncapped), so this range
            // just needs enough headroom that no realistic UI tree/offset combination overflows
            // it and gets near/far-clipped away entirely; 1024 is far beyond this engine's
            // expected UI nesting depth.
            constexpr float k_ui_depth_near = -1024.0f;
            constexpr float k_ui_depth_far  = 1024.0f;
            const glm::mat4 screen_to_clip  = glm::ortho(
                0.0f,
                static_cast<float>(image_metadata.extent.width),
                static_cast<float>(image_metadata.extent.height),
                0.0f,
                k_ui_depth_near,
                k_ui_depth_far);
            m_simple_pipeline.draw(command_buffer, scene.simple_objects(), screen_to_clip);
            m_simple_pipeline.draw_dynamic(command_buffer, scene.dynamic_simple_draws(), screen_to_clip);
            vkCmdEndRendering(command_buffer);
        }
        m_gpu_zones.write_end(command_buffer, frame_in_flight_index, gpu_zone_id::swapchain_pass);

        image_dependency(command_buffer, target_image, offscreen ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, offscreen ? VK_PIPELINE_STAGE_ALL_COMMANDS_BIT : VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, offscreen ? VK_ACCESS_SHADER_READ_BIT : 0);
        m_gpu_zones.write_end(command_buffer, frame_in_flight_index, gpu_zone_id::frame);
        throw_if_vk_fail(vkEndCommandBuffer(command_buffer), "vkEndCommandBuffer");
    }

    auto draw_frame(const render_submit_desc& submit, bool offscreen) -> std::uint64_t {
        perf_zone_cpu cpu_zone("draw_frame");

        const auto&    context = device_context::instance();
        const VkDevice device  = context.device();
        const uint32_t current = m_current_frame_in_flight;

        const VkFence frame_finished = m_v_frame_finished[current].get();

        // Every graphics submission uses one queue, so completion of serial S also proves every
        // earlier serial complete. Consume this slot's association now; it gets a new serial only
        // if this draw_frame call reaches vkQueueSubmit below.
        const std::uint64_t completed_serial = m_v_frame_submission_serial[current];
        if (completed_serial != 0)
            m_completed_submission_serial = std::max(m_completed_submission_serial, completed_serial);
        m_v_frame_submission_serial[current] = 0;

        // begin_frame_uploads() already waited for slot `current` before writing its UI data. That
        // proves this slot's last
        // submission — which wrote these same timestamps, m_max_frames_in_flight frames ago — is
        // complete, so reading them back now can't race the GPU still writing them.
        m_gpu_zones.readback(device, current);

        drain_cancelled_primary_mesh_uploads();
        flush_primary_mesh_retirements();
        process_primary_mesh_uploads();
        drain_cancelled_primary_mesh_uploads();
        flush_primary_mesh_retirements();

        uint32_t          image_index{0};
        const VkSemaphore image_available = m_v_image_available[current].get();
        VkResult          acquire_result  = VK_SUCCESS;
        if (!offscreen) {
            if (!acquire_swapchain_image())
                return 0;
            image_index         = m_acquired_image_index;
            acquire_result      = m_acquire_result;
            m_wz_image_acquired = false;
        }

        // Count only submissions that are going to record commands, including offscreen draws.
        submit.p_scene->flush_pending_destructions(m_max_frames_in_flight);
        const VkCommandBuffer command_buffer = m_v_command_lists[current]->get();
        throw_if_vk_fail(vkResetCommandBuffer(command_buffer, 0), "vkResetCommandBuffer");
        record_commands(current, submit, offscreen ? *submit.p_view : *m_v_deferred_view[current], offscreen ? *submit.color_target : window().image(image_index), offscreen ? *submit.depth_target : m_v_depth_image[current], offscreen);

        // render_finished stays indexed by swapchain image (not frame-in-flight slot) — signaling
        // per presented image, rather than per frame-in-flight slot, is what avoids a semaphore
        // being re-signaled before the presentation engine has consumed its previous wait when
        // the two counts differ from each other.
        const VkSemaphore          render_finished = offscreen ? VK_NULL_HANDLE : m_v_render_finished[image_index].get();
        const VkPipelineStageFlags wait_stage{VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT};
        const VkSubmitInfo         submit_info{
            .sType                = VK_STRUCTURE_TYPE_SUBMIT_INFO,
            .waitSemaphoreCount   = offscreen ? 0u : 1u,
            .pWaitSemaphores      = offscreen ? nullptr : &image_available,
            .pWaitDstStageMask    = offscreen ? nullptr : &wait_stage,
            .commandBufferCount   = 1,
            .pCommandBuffers      = &command_buffer,
            .signalSemaphoreCount = offscreen ? 0u : 1u,
            .pSignalSemaphores    = offscreen ? nullptr : &render_finished,
        };
        throw_if_vk_fail(vkResetFences(device, 1, &frame_finished), "vkResetFences");
        throw_if_vk_fail(vkQueueSubmit(m_render_queue.handle, 1, &submit_info, frame_finished), "vkQueueSubmit");
        const auto serial                    = ++m_last_submitted_serial;
        m_v_frame_submission_serial[current] = serial;
        m_current_frame_in_flight            = (current + 1) % m_max_frames_in_flight;
        if (offscreen)
            return serial;

        const VkSwapchainKHR   swapchain = window().swapchain();
        const VkPresentInfoKHR present_info{
            .sType              = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
            .waitSemaphoreCount = 1,
            .pWaitSemaphores    = &render_finished,
            .swapchainCount     = 1,
            .pSwapchains        = &swapchain,
            .pImageIndices      = &image_index,
        };
        VkResult present_result;
        {
            perf_zone_cpu wait_zone("present", std::source_location::current(), {}, zone_kind::cpu_wait);
            present_result = vkQueuePresentKHR(m_render_queue.handle, &present_info);
        }
        const bool wz_framebuffer_resized = window().consume_framebuffer_resized();

        if (present_result == VK_ERROR_OUT_OF_DATE_KHR || present_result == VK_SUBOPTIMAL_KHR || acquire_result == VK_SUBOPTIMAL_KHR ||
            wz_framebuffer_resized) {
            recreate_swapchain();
        } else {
            throw_if_vk_fail(present_result, "vkQueuePresentKHR");
        }
        return serial;
    }

    auto recreate_swapchain() -> void {
        // A minimized window has no area; keep the old swapchain until it has one again.
        const auto [width, height] = window().framebuffer_size();
        if (width == 0 || height == 0) {
            window().mark_framebuffer_resized();
            return;
        }
        if (window().wz_should_close())
            return;

        device_context::instance().wait_idle();
        // The size above comes from the main thread and may lag behind the surface's own.
        if (!window().wz_surface_has_area()) {
            window().mark_framebuffer_resized();
            return;
        }
        drain_cancelled_primary_mesh_uploads();
        mark_all_submissions_complete();
        {
            // Pipelines depend on swapchain/deferred-view formats, so drop them before rebuilding image resources.
            m_simple_pipeline.reset_pipeline();
            m_primary_pipeline.reset_pipeline();
        }
        destroy_swapchain();
        create_swapchain();
        m_simple_pipeline.recreate_pipeline(window().format(), k_depth_format);
        m_primary_pipeline.recreate_pipeline(m_v_deferred_view[0]->formats(), window().format());
    }

    auto destroy_swapchain() noexcept -> void {
        m_v_render_finished.clear();
        m_v_deferred_view.clear();
        m_v_depth_image.clear();

        if (m_p_window)
            m_p_window->reset_swapchain();
    }

    auto cleanup() noexcept -> void {
        {
            std::scoped_lock lock{m_primary_mesh_upload_mutex};
            m_wz_accepting_primary_mesh_uploads = false;
        }

        auto& context = device_context::instance();
        context.wait_idle_noexcept();

        // Device idle is stronger than every per-frame fence. Retired resources can be released
        // normally before the pipelines are reset; any untaken completed upload is then released
        // by the pool reset immediately below.
        mark_all_submissions_complete();

        {
            std::scoped_lock lock{m_primary_mesh_upload_mutex};
            m_primary_mesh_upload_queue = {};
            m_primary_mesh_uploads.clear();
            m_primary_mesh_queued_bytes        = 0;
            m_primary_mesh_stale_queue_entries = 0;
            m_next_primary_mesh_upload_ticket  = 1;
        }

        m_simple_pipeline.reset();
        m_primary_pipeline.reset();

        m_primary_mesh_retirements.clear();
        m_last_submitted_serial       = 0;
        m_completed_submission_serial = 0;

        m_v_frame_finished.clear();
        m_v_frame_submission_serial.clear();
        m_v_image_available.clear();
        m_v_command_lists.clear();
        m_command_lists.clear();
        m_render_queue = {};
        m_upload_queue = {};
        m_v_frame_uploads.clear();
        m_gpu_zones.shutdown(); // must destroy its query pools before context.reset_device() below

        m_shader_manager.reset();
        destroy_swapchain();

        context.reset_device();
        if (m_p_window)
            m_p_window->reset_surface();
        m_p_window = nullptr;
        context.reset();
    }
};
} // namespace graphics
