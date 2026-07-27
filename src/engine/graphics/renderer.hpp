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

#include "engine/exception.hpp"
#include "engine/graphics/command_list.hpp"
#include "engine/graphics/device_context.hpp"
#include "engine/graphics/frame_upload_buffer.hpp"
#include "engine/graphics/gpu_image.hpp"
#include "engine/graphics/gpu_queue.hpp"
#include "engine/graphics/pipeline_simple/pipeline_simple.hpp"
#include "engine/graphics/render_scene.hpp"
#include "engine/graphics/render_view_gpu.hpp"
#include "engine/graphics/rendered_window.hpp"
#include "engine/graphics/shader_manager.hpp"
#include "engine/graphics/vk_obj_raii.hpp"
#include "engine/graphics/vk_util.hpp"
#include "engine/perf/gpu_timestamps.hpp"
#include "engine/perf/zone_marker.hpp"
#include "utils/platform_specific.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fmt/format.h>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <glm/ext/matrix_clip_space.hpp>
#include <glm/ext/matrix_float4x4.hpp>
#include <glm/ext/vector_float3.hpp>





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
        }

        fmt::print("RetroDrive Vulkan 1.4 renderer started on {}\n", device_context::instance().device_name());
    }

    auto poll_events() -> void {
        rendered_window::poll_events();
    }

    auto wz_should_close() const noexcept -> bool {
        return !m_p_window || m_p_window->wz_should_close();
    }

    auto wait_idle() -> void {
        device_context::instance().wait_idle();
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
                                      std::span<const std::uint32_t>                 indices = {}) -> handle_mesh_asset {
        return m_primary_pipeline.upload_mesh_blocking(vertices, indices);
    }

    auto upload_primary_material_blocking(texture_rgba8_desc           base_color,
                                          texture_rgba8_desc           normal,
                                          texture_rgba8_desc           metallic_roughness,
                                          primary_pbr_material_factors factors = {}) -> handle_primary_pbr_material {
        return m_primary_pipeline.upload_material_blocking(base_color, normal, metallic_roughness, factors, m_upload_queue);
    }

    // Resets this frame-in-flight slot's dynamic-upload ring and returns it so the caller can
    // write this frame's dynamic content (e.g. UI/DOM quads) into it *before* calling
    // render_submit() — render_submit() itself no longer resets the ring, since anything written
    // into it has to land before record_commands() runs. Indexed by m_current_frame_in_flight,
    // which draw_frame() only advances at the very end of its call, so this always resets the
    // same slot record_commands()/draw_frame() are about to use this frame, not a slot whose
    // previous submission might still be executing on the GPU. Must be called at most once per
    // frame, before render_submit(); a debug build catches a missed call rather than silently
    // recording whatever was left over from last frame.
    auto begin_frame_uploads() noexcept -> frame_upload_ring& {
#ifndef NDEBUG
        m_wz_frame_uploads_begun = true;
#endif
        return m_v_frame_uploads[m_current_frame_in_flight]->begin_frame();
    }

    auto render_submit(const render_submit_desc& submit) -> void {
        if (!submit.p_scene)
            return;

#ifndef NDEBUG
        if (!m_wz_frame_uploads_begun)
            throw engine_exception(engine_error_code::vulkan_call_failed, "renderer::render_submit called without begin_frame_uploads first");
        m_wz_frame_uploads_begun = false;
#endif
        draw_frame(*submit.p_scene, submit.world_to_clip, submit.camera_world_position, submit.lighting);
    }

private:
    static constexpr VkFormat k_depth_format = VK_FORMAT_D32_SFLOAT;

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
    std::uint32_t                    m_max_frames_in_flight{1};
    std::uint32_t                    m_current_frame_in_flight{0};

    gpu_queue             m_render_queue;
    gpu_queue             m_upload_queue;
    // Per-frame-in-flight slot, size m_max_frames_in_flight — see the comment where this is
    // populated in initialize() for why a single shared instance isn't safe here.
    std::vector<std::unique_ptr<frame_upload_buffer>> m_v_frame_uploads;
    gpu_zone_recorder     m_gpu_zones;
    std::filesystem::path m_shader_directory;
#ifndef NDEBUG
    bool m_wz_frame_uploads_begun{false};
#endif

    auto window() noexcept -> rendered_window& {
        return *m_p_window;
    }

    auto window() const noexcept -> const rendered_window& {
        return *m_p_window;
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

    auto record_commands(uint32_t                   image_index,
                         uint32_t                   frame_in_flight_index,
                         const render_scene&        scene,
                         const glm::mat4&           world_to_clip,
                         const glm::vec3&           camera_world_position,
                         const lighting_frame_data& lighting) -> void {
        perf_zone_cpu cpu_zone("record_commands");

        auto&       target_image   = window().image(image_index);
        const auto& image_metadata = target_image.metadata();
        const auto  command_buffer = m_v_command_lists[frame_in_flight_index]->get();
        gpu_image&  depth_image    = m_v_depth_image[frame_in_flight_index];

        const VkCommandBufferBeginInfo begin_info{
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
            .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
        };
        throw_if_vk_fail(vkBeginCommandBuffer(command_buffer, &begin_info), "vkBeginCommandBuffer");

        m_gpu_zones.reset(command_buffer, frame_in_flight_index);
        m_gpu_zones.write_begin(command_buffer, frame_in_flight_index, gpu_zone_id::frame);

        const bool wz_primary_rendered = m_primary_pipeline.render_deferred(
            command_buffer,
            frame_in_flight_index,
            scene.primary_objects(),
            world_to_clip,
            camera_world_position,
            lighting,
            *m_v_deferred_view[frame_in_flight_index],
            target_image,
            m_gpu_zones);
        const bool wz_swapchain_pass_needed =
            !scene.simple_objects().empty() || !scene.dynamic_simple_draws().empty() || !wz_primary_rendered;

        const VkImageSubresourceRange color_subresource_range{
            .aspectMask = image_metadata.aspect_mask,
            .levelCount = image_metadata.mip_levels,
            .layerCount = image_metadata.array_layers,
        };

        // Always bracket this zone, even when the pass itself is skipped (a zero-width span is
        // fine — see render_deferred's matching comment on gbuffer/resolve for why an
        // unconditionally-written pair matters for readback()).
        m_gpu_zones.write_begin(command_buffer, frame_in_flight_index, gpu_zone_id::swapchain_pass);
        if (wz_swapchain_pass_needed) {
            if (target_image.get_layout() != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL) {
                const VkPipelineStageFlags to_color_src_stage =
                    target_image.get_layout() == VK_IMAGE_LAYOUT_UNDEFINED ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT : VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
                const VkImageMemoryBarrier to_color{
                    .sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                    .srcAccessMask       = 0,
                    .dstAccessMask       = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                    .oldLayout           = target_image.get_layout(),
                    .newLayout           = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                    .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .image               = target_image.handle(),
                    .subresourceRange    = color_subresource_range,
                };
                vkCmdPipelineBarrier(
                    command_buffer,
                    to_color_src_stage,
                    VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                    0,
                    0,
                    nullptr,
                    0,
                    nullptr,
                    1,
                    &to_color);
                target_image.set_layout(VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
            }

            if (depth_image.get_layout() != VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL) {
                const auto&                   depth_metadata = depth_image.metadata();
                const VkImageSubresourceRange depth_subresource_range{
                    .aspectMask = depth_metadata.aspect_mask,
                    .levelCount = depth_metadata.mip_levels,
                    .layerCount = depth_metadata.array_layers,
                };
                const VkImageMemoryBarrier to_depth{
                    .sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                    .dstAccessMask       = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                    .oldLayout           = depth_image.get_layout(),
                    .newLayout           = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
                    .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .image               = depth_image.handle(),
                    .subresourceRange    = depth_subresource_range,
                };
                vkCmdPipelineBarrier(
                    command_buffer,
                    VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                    VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT,
                    0,
                    0,
                    nullptr,
                    0,
                    nullptr,
                    1,
                    &to_depth);
                depth_image.set_layout(VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL);
            }

            const VkClearValue clear_color{
                .color = {{0.015f, 0.02f, 0.04f, 1.0f}},
            };
            const VkRenderingAttachmentInfo color_attachment{
                .sType       = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                .imageView   = target_image.view(),
                .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                .loadOp      = wz_primary_rendered ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR,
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
                .storeOp     = VK_ATTACHMENT_STORE_OP_DONT_CARE,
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
            // of the 3D camera's world_to_clip. Matches this renderer's negative-viewport-height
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

        if (target_image.get_layout() != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL) {
            const VkImageMemoryBarrier to_color{
                .sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                .srcAccessMask       = 0,
                .dstAccessMask       = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                .oldLayout           = target_image.get_layout(),
                .newLayout           = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image               = target_image.handle(),
                .subresourceRange    = color_subresource_range,
            };
            vkCmdPipelineBarrier(
                command_buffer,
                VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                0,
                0,
                nullptr,
                0,
                nullptr,
                1,
                &to_color);
            target_image.set_layout(VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        }

        const VkImageMemoryBarrier to_present{
            .sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask       = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            .dstAccessMask       = 0,
            .oldLayout           = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            .newLayout           = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image               = target_image.handle(),
            .subresourceRange    = color_subresource_range,
        };
        vkCmdPipelineBarrier(
            command_buffer,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
            0,
            0,
            nullptr,
            0,
            nullptr,
            1,
            &to_present);
        m_gpu_zones.write_end(command_buffer, frame_in_flight_index, gpu_zone_id::frame);
        throw_if_vk_fail(vkEndCommandBuffer(command_buffer), "vkEndCommandBuffer");
        target_image.set_layout(VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    }

    auto draw_frame(render_scene&              scene,
                    const glm::mat4&           world_to_clip,
                    const glm::vec3&           camera_world_position,
                    const lighting_frame_data& lighting) -> void {
        perf_zone_cpu cpu_zone("draw_frame");

        const auto&    context = device_context::instance();
        const VkDevice device  = context.device();
        const uint32_t current = m_current_frame_in_flight;

        const VkFence frame_finished = m_v_frame_finished[current].get();
        throw_if_vk_fail(vkWaitForFences(device, 1, &frame_finished, VK_TRUE, UINT64_MAX), "vkWaitForFences");

        // Safe exactly here, and only here: the wait above just proved slot `current`'s last
        // submission — which wrote these same timestamps, m_max_frames_in_flight frames ago — is
        // complete, so reading them back now can't race the GPU still writing them.
        m_gpu_zones.readback(device, current);

        // The wait above just proved this frame-in-flight slot's most recent submission is
        // complete; render_scene::flush_pending_destructions() itself accounts for the fact that
        // proves only one of the m_max_frames_in_flight slots, not all of them (see its comment).
        scene.flush_pending_destructions(m_max_frames_in_flight);

        uint32_t          image_index{0};
        const VkSemaphore image_available = m_v_image_available[current].get();
        const auto        acquire_result =
            vkAcquireNextImageKHR(device, window().swapchain(), UINT64_MAX, image_available, VK_NULL_HANDLE, &image_index);
        if (acquire_result == VK_ERROR_OUT_OF_DATE_KHR) {
            recreate_swapchain();
            return;
        }
        if (acquire_result != VK_SUCCESS && acquire_result != VK_SUBOPTIMAL_KHR)
            throw_if_vk_fail(acquire_result, "vkAcquireNextImageKHR");

        throw_if_vk_fail(vkResetFences(device, 1, &frame_finished), "vkResetFences");
        const VkCommandBuffer command_buffer = m_v_command_lists[current]->get();
        throw_if_vk_fail(vkResetCommandBuffer(command_buffer, 0), "vkResetCommandBuffer");
        record_commands(image_index, current, scene, world_to_clip, camera_world_position, lighting);

        // render_finished stays indexed by swapchain image (not frame-in-flight slot) — signaling
        // per presented image, rather than per frame-in-flight slot, is what avoids a semaphore
        // being re-signaled before the presentation engine has consumed its previous wait when
        // the two counts differ from each other.
        const VkSemaphore          render_finished = m_v_render_finished[image_index].get();
        const VkPipelineStageFlags wait_stage{VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT};
        const VkSubmitInfo         submit_info{
            .sType                = VK_STRUCTURE_TYPE_SUBMIT_INFO,
            .waitSemaphoreCount   = 1,
            .pWaitSemaphores      = &image_available,
            .pWaitDstStageMask    = &wait_stage,
            .commandBufferCount   = 1,
            .pCommandBuffers      = &command_buffer,
            .signalSemaphoreCount = 1,
            .pSignalSemaphores    = &render_finished,
        };
        throw_if_vk_fail(vkQueueSubmit(m_render_queue.handle, 1, &submit_info, frame_finished), "vkQueueSubmit");

        const VkSwapchainKHR   swapchain = window().swapchain();
        const VkPresentInfoKHR present_info{
            .sType              = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
            .waitSemaphoreCount = 1,
            .pWaitSemaphores    = &render_finished,
            .swapchainCount     = 1,
            .pSwapchains        = &swapchain,
            .pImageIndices      = &image_index,
        };
        const auto present_result         = vkQueuePresentKHR(m_render_queue.handle, &present_info);
        const bool wz_framebuffer_resized = window().consume_framebuffer_resized();

        m_current_frame_in_flight = (current + 1) % m_max_frames_in_flight;

        if (present_result == VK_ERROR_OUT_OF_DATE_KHR || present_result == VK_SUBOPTIMAL_KHR || acquire_result == VK_SUBOPTIMAL_KHR ||
            wz_framebuffer_resized) {
            recreate_swapchain();
        } else {
            throw_if_vk_fail(present_result, "vkQueuePresentKHR");
        }
    }

    auto recreate_swapchain() -> void {
        auto [width, height] = window().framebuffer_size();
        while ((width == 0 || height == 0) && !window().wz_should_close()) {
            rendered_window::wait_events();
            const auto framebuffer_size = window().framebuffer_size();
            width                       = framebuffer_size.first;
            height                      = framebuffer_size.second;
        }
        if (window().wz_should_close())
            return;

        device_context::instance().wait_idle();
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
        auto& context = device_context::instance();
        context.wait_idle_noexcept();

        m_simple_pipeline.reset();
        m_primary_pipeline.reset();

        m_v_frame_finished.clear();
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
