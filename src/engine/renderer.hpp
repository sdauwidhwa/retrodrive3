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

#include "engine/device_context.hpp"
#include "engine/exception.hpp"
#include "engine/pipeline_simple/pipeline_simple.hpp"
#include "engine/render_scene.hpp"
#include "engine/rendered_window.hpp"
#include "engine/shader_manager.hpp"
#include "engine/vk_obj_raii.hpp"
#include "utils/platform_specific.hpp"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <fmt/format.h>
#include <span>
#include <string>
#include <string_view>
#include <vector>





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

    auto run() -> void {
        init();
        fmt::print("RetroDrive Vulkan 1.4 renderer started on {}\n", device_context::instance().device_name());

        while (!m_window.wz_should_close()) {
            rendered_window::poll_events();
            draw_frame(m_smoke_scene);
        }

        device_context::instance().wait_idle();
    }

    auto upload_simple_mesh_blocking(std::span<const rendered_object_simple_vertex> vertices,
                                     std::span<const std::uint32_t>                 indices = {}) -> handle_mesh_asset {
        return m_simple_pipeline.upload_mesh_blocking(vertices, indices);
    }

    auto render_submit(const render_submit_desc& submit) -> void {
        if (submit.p_scene)
            draw_frame(*submit.p_scene);
    }

private:
    static constexpr uint32_t k_window_width  = 1280;
    static constexpr uint32_t k_window_height = 720;

    rendered_window m_window;
    bool            m_wz_framebuffer_resized{false};
    render_scene    m_smoke_scene;

    std::vector<vk_semaphore> m_v_render_finished;

    shader_manager  m_shader_manager;
    pipeline_simple m_simple_pipeline;

    vk_command_pool m_command_pool;
    VkCommandBuffer m_command_buffer{VK_NULL_HANDLE};
    vk_semaphore    m_image_available;
    vk_fence        m_frame_finished;

    static auto framebuffer_resize_callback(GLFWwindow* p_window, int, int) -> void {
        auto* p_renderer                     = static_cast<renderer*>(glfwGetWindowUserPointer(p_window));
        p_renderer->m_wz_framebuffer_resized = true;
    }

    auto init() -> void {
        m_window.initialize(k_window_width, k_window_height, "RetroDrive - Vulkan Hello World", this, framebuffer_resize_callback);

        device_context::instance().initialize(rendered_window::required_instance_extensions());
        m_window.create_surface();
        device_context::instance().initialize_device(m_window.surface());
        create_swapchain();
        create_render_pipelines();
        create_commands();
        create_sync_objects();
        create_smoke_scene();
    }

    auto create_swapchain() -> void {
        m_window.create_swapchain();
        m_v_render_finished.reserve(m_window.image_count());

        const VkDevice device = device_context::instance().device();
        for (std::size_t index = 0; index < m_window.image_count(); ++index) {
            const VkSemaphoreCreateInfo semaphore_info{
                .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
            };
            auto& semaphore = m_v_render_finished.emplace_back();
            throw_if_vk_fail(vkCreateSemaphore(device, &semaphore_info, nullptr, semaphore.put(device)), "vkCreateSemaphore");
        }
    }

    auto create_render_pipelines() -> void {
        const auto shader_directory = executable_directory() / "shaders";
        m_shader_manager.initialize();
        m_simple_pipeline.initialize(m_shader_manager, shader_directory, m_window.format());
    }

    auto create_commands() -> void {
        const VkCommandPoolCreateInfo pool_info{
            .sType            = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
            .flags            = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
            .queueFamilyIndex = device_context::instance().queue_family(),
        };
        const VkDevice device = device_context::instance().device();
        throw_if_vk_fail(vkCreateCommandPool(device, &pool_info, nullptr, m_command_pool.put(device)), "vkCreateCommandPool");

        const VkCommandBufferAllocateInfo allocate_info{
            .sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
            .commandPool        = m_command_pool.get(),
            .level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
            .commandBufferCount = 1,
        };
        throw_if_vk_fail(vkAllocateCommandBuffers(device, &allocate_info, &m_command_buffer), "vkAllocateCommandBuffers");
    }

    auto create_sync_objects() -> void {
        const VkDevice              device = device_context::instance().device();
        const VkSemaphoreCreateInfo semaphore_info{
            .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
        };
        throw_if_vk_fail(vkCreateSemaphore(device, &semaphore_info, nullptr, m_image_available.put(device)), "vkCreateSemaphore");

        const VkFenceCreateInfo fence_info{
            .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,
            .flags = VK_FENCE_CREATE_SIGNALED_BIT,
        };
        throw_if_vk_fail(vkCreateFence(device, &fence_info, nullptr, m_frame_finished.put(device)), "vkCreateFence");
    }

    auto create_smoke_scene() -> void {
        const std::array<rendered_object_simple_vertex, 3> vertices{
            rendered_object_simple_vertex{.position = {0.0f, -0.65f, 0.0f}, .color = {0.95f, 0.25f, 0.20f, 1.0f}},
            rendered_object_simple_vertex{.position = {0.6f, 0.55f, 0.0f},  .color = {0.20f, 0.85f, 0.35f, 1.0f}},
            rendered_object_simple_vertex{.position = {-0.6f, 0.55f, 0.0f}, .color = {0.20f, 0.45f, 1.00f, 1.0f}},
        };
        const std::array<std::uint32_t, 3> indices{0, 1, 2};

        rendered_object_simple object;
        object.mesh       = upload_simple_mesh_blocking(vertices, indices);
        object.mesh_state = render_asset_state::ready;
        object.color      = {1.0f, 1.0f, 1.0f, 1.0f};
        m_smoke_scene.clear();
        m_smoke_scene.create_simple(object);
    }

    auto record_commands(uint32_t image_index, const render_scene& scene) -> void {
        auto&       target_image   = m_window.image(image_index);
        const auto& image_metadata = target_image.metadata();

        const VkCommandBufferBeginInfo begin_info{
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
            .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
        };
        throw_if_vk_fail(vkBeginCommandBuffer(m_command_buffer, &begin_info), "vkBeginCommandBuffer");

        const VkImageSubresourceRange color_subresource_range{
            .aspectMask = image_metadata.aspect_mask,
            .levelCount = image_metadata.mip_levels,
            .layerCount = image_metadata.array_layers,
        };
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
            m_command_buffer,
            to_color_src_stage,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            0,
            0,
            nullptr,
            0,
            nullptr,
            1,
            &to_color);

        const VkClearValue clear_color{
            .color = {{0.015f, 0.02f, 0.04f, 1.0f}},
        };
        const VkRenderingAttachmentInfo color_attachment{
            .sType       = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
            .imageView   = target_image.view(),
            .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            .loadOp      = VK_ATTACHMENT_LOAD_OP_CLEAR,
            .storeOp     = VK_ATTACHMENT_STORE_OP_STORE,
            .clearValue  = clear_color,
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
        };
        vkCmdBeginRendering(m_command_buffer, &rendering_info);

        const VkViewport viewport{
            .x        = 0.0f,
            .y        = 0.0f,
            .width    = static_cast<float>(image_metadata.extent.width),
            .height   = static_cast<float>(image_metadata.extent.height),
            .minDepth = 0.0f,
            .maxDepth = 1.0f,
        };
        const VkRect2D scissor = render_area;
        vkCmdSetViewport(m_command_buffer, 0, 1, &viewport);
        vkCmdSetScissor(m_command_buffer, 0, 1, &scissor);
        m_simple_pipeline.draw(m_command_buffer, scene.simple_objects());
        vkCmdEndRendering(m_command_buffer);

        const VkImageMemoryBarrier to_present{
            .sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask       = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            .dstAccessMask       = 0,
            .oldLayout           = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            .newLayout           = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image               = target_image.handle(),
            .subresourceRange    = to_color.subresourceRange,
        };
        vkCmdPipelineBarrier(
            m_command_buffer,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
            0,
            0,
            nullptr,
            0,
            nullptr,
            1,
            &to_present);
        throw_if_vk_fail(vkEndCommandBuffer(m_command_buffer), "vkEndCommandBuffer");
        target_image.set_layout(VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    }

    auto draw_frame(const render_scene& scene) -> void {
        const auto&    context = device_context::instance();
        const VkDevice device  = context.device();
        const VkQueue  queue   = context.queue();

        const VkFence frame_finished = m_frame_finished.get();
        throw_if_vk_fail(vkWaitForFences(device, 1, &frame_finished, VK_TRUE, UINT64_MAX), "vkWaitForFences");

        uint32_t          image_index{0};
        const VkSemaphore image_available = m_image_available.get();
        const auto        acquire_result =
            vkAcquireNextImageKHR(device, m_window.swapchain(), UINT64_MAX, image_available, VK_NULL_HANDLE, &image_index);
        if (acquire_result == VK_ERROR_OUT_OF_DATE_KHR) {
            recreate_swapchain();
            return;
        }
        if (acquire_result != VK_SUCCESS && acquire_result != VK_SUBOPTIMAL_KHR)
            throw_if_vk_fail(acquire_result, "vkAcquireNextImageKHR");

        throw_if_vk_fail(vkResetFences(device, 1, &frame_finished), "vkResetFences");
        throw_if_vk_fail(vkResetCommandBuffer(m_command_buffer, 0), "vkResetCommandBuffer");
        record_commands(image_index, scene);

        const VkSemaphore          render_finished = m_v_render_finished[image_index].get();
        const VkPipelineStageFlags wait_stage{VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT};
        const VkSubmitInfo         submit_info{
            .sType                = VK_STRUCTURE_TYPE_SUBMIT_INFO,
            .waitSemaphoreCount   = 1,
            .pWaitSemaphores      = &image_available,
            .pWaitDstStageMask    = &wait_stage,
            .commandBufferCount   = 1,
            .pCommandBuffers      = &m_command_buffer,
            .signalSemaphoreCount = 1,
            .pSignalSemaphores    = &render_finished,
        };
        throw_if_vk_fail(vkQueueSubmit(queue, 1, &submit_info, frame_finished), "vkQueueSubmit");

        const VkSwapchainKHR   swapchain = m_window.swapchain();
        const VkPresentInfoKHR present_info{
            .sType              = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
            .waitSemaphoreCount = 1,
            .pWaitSemaphores    = &render_finished,
            .swapchainCount     = 1,
            .pSwapchains        = &swapchain,
            .pImageIndices      = &image_index,
        };
        const auto present_result = vkQueuePresentKHR(queue, &present_info);

        if (present_result == VK_ERROR_OUT_OF_DATE_KHR || present_result == VK_SUBOPTIMAL_KHR || acquire_result == VK_SUBOPTIMAL_KHR ||
            m_wz_framebuffer_resized) {
            m_wz_framebuffer_resized = false;
            recreate_swapchain();
        } else {
            throw_if_vk_fail(present_result, "vkQueuePresentKHR");
        }
    }

    auto recreate_swapchain() -> void {
        auto [width, height] = m_window.framebuffer_size();
        while ((width == 0 || height == 0) && !m_window.wz_should_close()) {
            rendered_window::wait_events();
            const auto framebuffer_size = m_window.framebuffer_size();
            width                       = framebuffer_size.first;
            height                      = framebuffer_size.second;
        }
        if (m_window.wz_should_close())
            return;

        device_context::instance().wait_idle();
        destroy_pipeline();
        destroy_swapchain();
        create_swapchain();
        m_simple_pipeline.recreate_pipeline(m_window.format());
    }

    auto destroy_pipeline() noexcept -> void {
        m_simple_pipeline.reset_pipeline();
    }

    auto destroy_swapchain() noexcept -> void {
        m_v_render_finished.clear();

        m_window.reset_swapchain();
    }

    auto cleanup() noexcept -> void {
        auto& context = device_context::instance();
        context.wait_idle_noexcept();

        m_smoke_scene.clear();
        m_simple_pipeline.reset();

        m_frame_finished.reset();
        m_image_available.reset();
        m_command_pool.reset();
        m_command_buffer = VK_NULL_HANDLE;

        m_shader_manager.reset();
        destroy_swapchain();

        context.reset_device();
        m_window.reset();
        context.reset();
    }
};
