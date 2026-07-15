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
#include "engine/rendered_window.hpp"
#include "engine/shader_manager.hpp"
#include "utils/platform_specific.hpp"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <fmt/format.h>
#include <string>
#include <string_view>
#include <vector>

namespace renderer_detail {

inline auto check(VkResult result, std::string_view operation) -> void {
    if (result != VK_SUCCESS)
        throw engine_exception(engine_error_code::vulkan_call_failed, std::string(operation));
}

} // namespace renderer_detail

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
            draw_frame();
        }

        device_context::instance().wait_idle();
    }

private:
    static constexpr uint32_t k_window_width  = 1280;
    static constexpr uint32_t k_window_height = 720;

    rendered_window m_window;
    bool            m_wz_framebuffer_resized{false};

    std::vector<VkSemaphore> m_v_render_finished;

    shader_manager   m_shader_manager;
    VkShaderModule   m_vertex_shader{VK_NULL_HANDLE};
    VkShaderModule   m_fragment_shader{VK_NULL_HANDLE};
    VkPipelineLayout m_pipeline_layout{VK_NULL_HANDLE};
    VkPipeline       m_pipeline{VK_NULL_HANDLE};

    VkCommandPool   m_command_pool{VK_NULL_HANDLE};
    VkCommandBuffer m_command_buffer{VK_NULL_HANDLE};
    VkSemaphore     m_image_available{VK_NULL_HANDLE};
    VkFence         m_frame_finished{VK_NULL_HANDLE};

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
        create_shader_modules();
        create_pipeline_layout();
        create_pipeline();
        create_commands();
        create_sync_objects();
    }

    auto create_swapchain() -> void {
        m_window.create_swapchain();
        m_v_render_finished.reserve(m_window.image_count());

        const VkDevice device = device_context::instance().device();
        for (std::size_t index = 0; index < m_window.image_count(); ++index) {
            const VkSemaphoreCreateInfo semaphore_info{
                .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
            };
            VkSemaphore semaphore{VK_NULL_HANDLE};
            renderer_detail::check(vkCreateSemaphore(device, &semaphore_info, nullptr, &semaphore), "vkCreateSemaphore");
            m_v_render_finished.push_back(semaphore);
        }
    }

    auto create_shader_modules() -> void {
        const auto shader_directory = executable_directory() / "shaders";
        m_shader_manager.initialize();
        m_vertex_shader   = m_shader_manager.load(shader_directory / "simple.vert.hlsl", L"vs_6_7");
        m_fragment_shader = m_shader_manager.load(shader_directory / "simple.frag.hlsl", L"ps_6_7");
    }

    auto create_pipeline_layout() -> void {
        const VkPipelineLayoutCreateInfo create_info{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        };
        renderer_detail::check(vkCreatePipelineLayout(device_context::instance().device(), &create_info, nullptr, &m_pipeline_layout),
                               "vkCreatePipelineLayout");
    }

    auto create_pipeline() -> void {
        const VkPipelineShaderStageCreateInfo vertex_stage{
            .sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage  = VK_SHADER_STAGE_VERTEX_BIT,
            .module = m_vertex_shader,
            .pName  = "main",
        };
        const VkPipelineShaderStageCreateInfo fragment_stage{
            .sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage  = VK_SHADER_STAGE_FRAGMENT_BIT,
            .module = m_fragment_shader,
            .pName  = "main",
        };
        const std::array<VkPipelineShaderStageCreateInfo, 2> v_stages{vertex_stage, fragment_stage};

        const VkPipelineVertexInputStateCreateInfo vertex_input{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
        };
        const VkPipelineInputAssemblyStateCreateInfo input_assembly{
            .sType    = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
            .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
        };
        const VkPipelineViewportStateCreateInfo viewport_state{
            .sType         = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
            .viewportCount = 1,
            .scissorCount  = 1,
        };
        const VkPipelineRasterizationStateCreateInfo rasterization{
            .sType       = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
            .polygonMode = VK_POLYGON_MODE_FILL,
            .cullMode    = VK_CULL_MODE_NONE,
            .frontFace   = VK_FRONT_FACE_COUNTER_CLOCKWISE,
            .lineWidth   = 1.0f,
        };
        const VkPipelineMultisampleStateCreateInfo multisample{
            .sType                = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
            .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
        };
        const VkPipelineColorBlendAttachmentState blend_attachment{
            .colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT,
        };
        const VkPipelineColorBlendStateCreateInfo color_blend{
            .sType           = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
            .attachmentCount = 1,
            .pAttachments    = &blend_attachment,
        };
        const std::array<VkDynamicState, 2>    v_dynamic_states{VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        const VkPipelineDynamicStateCreateInfo dynamic_state{
            .sType             = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
            .dynamicStateCount = static_cast<uint32_t>(v_dynamic_states.size()),
            .pDynamicStates    = v_dynamic_states.data(),
        };

        const VkFormat                      color_format = m_window.format();
        const VkPipelineRenderingCreateInfo rendering_info{
            .sType                   = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
            .colorAttachmentCount    = 1,
            .pColorAttachmentFormats = &color_format,
        };

        const VkGraphicsPipelineCreateInfo create_info{
            .sType               = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
            .pNext               = &rendering_info,
            .stageCount          = static_cast<uint32_t>(v_stages.size()),
            .pStages             = v_stages.data(),
            .pVertexInputState   = &vertex_input,
            .pInputAssemblyState = &input_assembly,
            .pViewportState      = &viewport_state,
            .pRasterizationState = &rasterization,
            .pMultisampleState   = &multisample,
            .pColorBlendState    = &color_blend,
            .pDynamicState       = &dynamic_state,
            .layout              = m_pipeline_layout,
        };
        renderer_detail::check(vkCreateGraphicsPipelines(device_context::instance().device(), VK_NULL_HANDLE, 1, &create_info, nullptr, &m_pipeline),
                               "vkCreateGraphicsPipelines");
    }

    auto create_commands() -> void {
        const VkCommandPoolCreateInfo pool_info{
            .sType            = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
            .flags            = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
            .queueFamilyIndex = device_context::instance().queue_family(),
        };
        const VkDevice device = device_context::instance().device();
        renderer_detail::check(vkCreateCommandPool(device, &pool_info, nullptr, &m_command_pool), "vkCreateCommandPool");

        const VkCommandBufferAllocateInfo allocate_info{
            .sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
            .commandPool        = m_command_pool,
            .level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
            .commandBufferCount = 1,
        };
        renderer_detail::check(vkAllocateCommandBuffers(device, &allocate_info, &m_command_buffer), "vkAllocateCommandBuffers");
    }

    auto create_sync_objects() -> void {
        const VkDevice              device = device_context::instance().device();
        const VkSemaphoreCreateInfo semaphore_info{
            .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
        };
        renderer_detail::check(vkCreateSemaphore(device, &semaphore_info, nullptr, &m_image_available), "vkCreateSemaphore");

        const VkFenceCreateInfo fence_info{
            .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,
            .flags = VK_FENCE_CREATE_SIGNALED_BIT,
        };
        renderer_detail::check(vkCreateFence(device, &fence_info, nullptr, &m_frame_finished), "vkCreateFence");
    }

    auto record_commands(uint32_t image_index) -> void {
        auto&       target_image   = m_window.image(image_index);
        const auto& image_metadata = target_image.metadata();

        const VkCommandBufferBeginInfo begin_info{
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
            .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
        };
        renderer_detail::check(vkBeginCommandBuffer(m_command_buffer, &begin_info), "vkBeginCommandBuffer");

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
        vkCmdBindPipeline(m_command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipeline);
        vkCmdDraw(m_command_buffer, 3, 1, 0, 0);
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
        renderer_detail::check(vkEndCommandBuffer(m_command_buffer), "vkEndCommandBuffer");
        target_image.set_layout(VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    }

    auto draw_frame() -> void {
        const auto&    context = device_context::instance();
        const VkDevice device  = context.device();
        const VkQueue  queue   = context.queue();

        renderer_detail::check(vkWaitForFences(device, 1, &m_frame_finished, VK_TRUE, UINT64_MAX), "vkWaitForFences");

        uint32_t   image_index{0};
        const auto acquire_result = vkAcquireNextImageKHR(device, m_window.swapchain(), UINT64_MAX, m_image_available, VK_NULL_HANDLE, &image_index);
        if (acquire_result == VK_ERROR_OUT_OF_DATE_KHR) {
            recreate_swapchain();
            return;
        }
        if (acquire_result != VK_SUCCESS && acquire_result != VK_SUBOPTIMAL_KHR)
            renderer_detail::check(acquire_result, "vkAcquireNextImageKHR");

        renderer_detail::check(vkResetFences(device, 1, &m_frame_finished), "vkResetFences");
        renderer_detail::check(vkResetCommandBuffer(m_command_buffer, 0), "vkResetCommandBuffer");
        record_commands(image_index);

        const VkPipelineStageFlags wait_stage{VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT};
        const VkSubmitInfo         submit_info{
            .sType                = VK_STRUCTURE_TYPE_SUBMIT_INFO,
            .waitSemaphoreCount   = 1,
            .pWaitSemaphores      = &m_image_available,
            .pWaitDstStageMask    = &wait_stage,
            .commandBufferCount   = 1,
            .pCommandBuffers      = &m_command_buffer,
            .signalSemaphoreCount = 1,
            .pSignalSemaphores    = &m_v_render_finished[image_index],
        };
        renderer_detail::check(vkQueueSubmit(queue, 1, &submit_info, m_frame_finished), "vkQueueSubmit");

        const VkSwapchainKHR   swapchain = m_window.swapchain();
        const VkPresentInfoKHR present_info{
            .sType              = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
            .waitSemaphoreCount = 1,
            .pWaitSemaphores    = &m_v_render_finished[image_index],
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
            renderer_detail::check(present_result, "vkQueuePresentKHR");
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
        create_pipeline();
    }

    auto destroy_pipeline() noexcept -> void {
        if (m_pipeline != VK_NULL_HANDLE) {
            vkDestroyPipeline(device_context::instance().device(), m_pipeline, nullptr);
            m_pipeline = VK_NULL_HANDLE;
        }
    }

    auto destroy_swapchain() noexcept -> void {
        const VkDevice device = device_context::instance().device();
        for (const auto semaphore : m_v_render_finished)
            vkDestroySemaphore(device, semaphore, nullptr);
        m_v_render_finished.clear();

        m_window.reset_swapchain();
    }

    auto cleanup() noexcept -> void {
        auto&          context = device_context::instance();
        const VkDevice device  = context.device();
        context.wait_idle_noexcept();

        if (device != VK_NULL_HANDLE) {
            if (m_frame_finished != VK_NULL_HANDLE) {
                vkDestroyFence(device, m_frame_finished, nullptr);
                m_frame_finished = VK_NULL_HANDLE;
            }
            if (m_image_available != VK_NULL_HANDLE) {
                vkDestroySemaphore(device, m_image_available, nullptr);
                m_image_available = VK_NULL_HANDLE;
            }
            if (m_command_pool != VK_NULL_HANDLE) {
                vkDestroyCommandPool(device, m_command_pool, nullptr);
                m_command_pool   = VK_NULL_HANDLE;
                m_command_buffer = VK_NULL_HANDLE;
            }
        }

        destroy_pipeline();
        if (m_pipeline_layout != VK_NULL_HANDLE && device != VK_NULL_HANDLE) {
            vkDestroyPipelineLayout(device, m_pipeline_layout, nullptr);
            m_pipeline_layout = VK_NULL_HANDLE;
        }
        m_shader_manager.reset();
        m_fragment_shader = VK_NULL_HANDLE;
        m_vertex_shader   = VK_NULL_HANDLE;
        if (device != VK_NULL_HANDLE)
            destroy_swapchain();

        context.reset_device();
        m_window.reset();
        context.reset();
    }
};
