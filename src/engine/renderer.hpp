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

#define GLFW_INCLUDE_VULKAN
#include "engine/shader_manager.hpp"
#include "engine/vk_util.hpp"
#include "utils/platform_specific.hpp"
#include <GLFW/glfw3.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <fmt/format.h>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace renderer_detail {

inline auto check(VkResult result, std::string_view operation) -> void {
    if (result != VK_SUCCESS)
        throw std::runtime_error(fmt::format("{} failed with Vulkan error {}", operation, static_cast<int>(result)));
}

inline auto
debug_callback(VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT, const VkDebugUtilsMessengerCallbackDataEXT* p_data, void*)
    -> VkBool32 {
    if (severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT)
        fmt::print(stderr, "[Vulkan] {}\n", p_data && p_data->pMessage ? p_data->pMessage : "Unknown validation message");
    return VK_FALSE;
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
        fmt::print("RetroDrive Vulkan 1.4 renderer started on {}\n", m_device_name);

        while (!glfwWindowShouldClose(m_p_window)) {
            glfwPollEvents();
            draw_frame();
        }

        renderer_detail::check(vkDeviceWaitIdle(m_device), "vkDeviceWaitIdle");
    }

private:
    static constexpr uint32_t k_window_width  = 1280;
    static constexpr uint32_t k_window_height = 720;

    GLFWwindow* m_p_window{nullptr};
    bool        m_wz_glfw_initialized{false};
    bool        m_wz_framebuffer_resized{false};

    VkInstance               m_instance{VK_NULL_HANDLE};
    VkDebugUtilsMessengerEXT m_debug_messenger{VK_NULL_HANDLE};
    VkSurfaceKHR             m_surface{VK_NULL_HANDLE};
    VkPhysicalDevice         m_physical_device{VK_NULL_HANDLE};
    VkDevice                 m_device{VK_NULL_HANDLE};
    VkQueue                  m_queue{VK_NULL_HANDLE};
    uint32_t                 m_queue_family{std::numeric_limits<uint32_t>::max()};
    std::string              m_device_name;

    VkSwapchainKHR           m_swapchain{VK_NULL_HANDLE};
    VkFormat                 m_swapchain_format{VK_FORMAT_UNDEFINED};
    VkExtent2D               m_swapchain_extent{};
    std::vector<VkImage>     m_v_swapchain_images;
    std::vector<VkImageView> m_v_swapchain_image_views;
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
        if (!glfwInit())
            throw std::runtime_error("GLFW initialization failed");
        m_wz_glfw_initialized = true;

        if (!glfwVulkanSupported())
            throw std::runtime_error("GLFW could not find a Vulkan loader");

        glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
        m_p_window = glfwCreateWindow(k_window_width, k_window_height, "RetroDrive - Vulkan Hello World", nullptr, nullptr);
        if (!m_p_window)
            throw std::runtime_error("GLFW window creation failed");
        glfwSetWindowUserPointer(m_p_window, this);
        glfwSetFramebufferSizeCallback(m_p_window, framebuffer_resize_callback);

        create_instance();
        renderer_detail::check(glfwCreateWindowSurface(m_instance, m_p_window, nullptr, &m_surface), "glfwCreateWindowSurface");
        pick_physical_device();
        create_device();
        create_swapchain();
        create_shader_modules();
        create_pipeline_layout();
        create_pipeline();
        create_commands();
        create_sync_objects();
    }

    auto create_instance() -> void {
        uint32_t loader_version{VK_API_VERSION_1_0};
        renderer_detail::check(vkEnumerateInstanceVersion(&loader_version), "vkEnumerateInstanceVersion");
        if (loader_version < VK_API_VERSION_1_4)
            throw std::runtime_error(fmt::format("Vulkan 1.4 is required; the loader provides {}.{}.{}",
                                                 VK_API_VERSION_MAJOR(loader_version),
                                                 VK_API_VERSION_MINOR(loader_version),
                                                 VK_API_VERSION_PATCH(loader_version)));

        uint32_t     glfw_extension_count{0};
        const char** pp_glfw_extensions = glfwGetRequiredInstanceExtensions(&glfw_extension_count);
        if (!pp_glfw_extensions || glfw_extension_count == 0)
            throw std::runtime_error("GLFW returned no Vulkan instance extensions");
        std::vector<const char*> v_extensions(pp_glfw_extensions, pp_glfw_extensions + glfw_extension_count);

        const auto available_extensions = vk_enum(vkEnumerateInstanceExtensionProperties, nullptr);
        const auto available_layers     = vk_enum(vkEnumerateInstanceLayerProperties);
        const auto wz_has_extension     = [&](const char* p_name) -> bool {
            return std::ranges::any_of(available_extensions,
                                       [&](const VkExtensionProperties& extension) { return std::string_view(extension.extensionName) == p_name; });
        };
        const auto wz_has_layer = [&](const char* p_name) -> bool {
            return std::ranges::any_of(available_layers, [&](const VkLayerProperties& layer) { return std::string_view(layer.layerName) == p_name; });
        };

        const bool wz_debug_utils = wz_has_extension(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
        const bool wz_validation  = wz_has_layer("VK_LAYER_KHRONOS_validation");
        if (wz_debug_utils)
            v_extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);

        std::vector<const char*> v_layers;
        if (wz_validation)
            v_layers.push_back("VK_LAYER_KHRONOS_validation");
        else
            fmt::print("Vulkan validation layer not found; continuing without it.\n");

        const VkApplicationInfo application_info{
            .sType              = VK_STRUCTURE_TYPE_APPLICATION_INFO,
            .pApplicationName   = "RetroDrive",
            .applicationVersion = VK_MAKE_API_VERSION(0, 0, 1, 0),
            .pEngineName        = "RetroDrive",
            .engineVersion      = VK_MAKE_API_VERSION(0, 0, 1, 0),
            .apiVersion         = VK_API_VERSION_1_4,
        };

        const VkDebugUtilsMessengerCreateInfoEXT debug_info{
            .sType           = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT,
            .messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT,
            .messageType =
                VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT,
            .pfnUserCallback = renderer_detail::debug_callback,
        };

        const VkInstanceCreateInfo create_info{
            .sType                   = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
            .pNext                   = wz_debug_utils && wz_validation ? &debug_info : nullptr,
            .pApplicationInfo        = &application_info,
            .enabledLayerCount       = static_cast<uint32_t>(v_layers.size()),
            .ppEnabledLayerNames     = v_layers.data(),
            .enabledExtensionCount   = static_cast<uint32_t>(v_extensions.size()),
            .ppEnabledExtensionNames = v_extensions.data(),
        };
        renderer_detail::check(vkCreateInstance(&create_info, nullptr, &m_instance), "vkCreateInstance");

        if (wz_debug_utils) {
            const auto create_debug_messenger =
                reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(vkGetInstanceProcAddr(m_instance, "vkCreateDebugUtilsMessengerEXT"));
            if (create_debug_messenger)
                renderer_detail::check(create_debug_messenger(m_instance, &debug_info, nullptr, &m_debug_messenger), "vkCreateDebugUtilsMessengerEXT");
        }
    }

    auto find_queue_family(VkPhysicalDevice physical_device) const -> uint32_t {
        const auto queue_families = vk_enum(vkGetPhysicalDeviceQueueFamilyProperties, physical_device);
        for (uint32_t index = 0; index < queue_families.size(); ++index) {
            VkBool32 wz_present_supported{VK_FALSE};
            renderer_detail::check(vkGetPhysicalDeviceSurfaceSupportKHR(physical_device, index, m_surface, &wz_present_supported),
                                   "vkGetPhysicalDeviceSurfaceSupportKHR");
            if ((queue_families[index].queueFlags & VK_QUEUE_GRAPHICS_BIT) && wz_present_supported)
                return index;
        }
        return std::numeric_limits<uint32_t>::max();
    }

    auto wz_device_suitable(VkPhysicalDevice physical_device) const -> bool {
        VkPhysicalDeviceProperties properties{};
        vkGetPhysicalDeviceProperties(physical_device, &properties);
        if (properties.apiVersion < VK_API_VERSION_1_4)
            return false;
        if (find_queue_family(physical_device) == std::numeric_limits<uint32_t>::max())
            return false;

        const auto extensions   = vk_enum(vkEnumerateDeviceExtensionProperties, physical_device, nullptr);
        const bool wz_swapchain = std::ranges::any_of(
            extensions,
            [](const VkExtensionProperties& extension) { return std::string_view(extension.extensionName) == VK_KHR_SWAPCHAIN_EXTENSION_NAME; });
        if (!wz_swapchain)
            return false;

        VkPhysicalDeviceVulkan13Features features_13{
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
        };
        VkPhysicalDeviceFeatures2 features{
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
            .pNext = &features_13,
        };
        vkGetPhysicalDeviceFeatures2(physical_device, &features);
        return features_13.dynamicRendering == VK_TRUE;
    }

    auto pick_physical_device() -> void {
        const auto physical_devices = vk_enum(vkEnumeratePhysicalDevices, m_instance);
        int32_t    best_score{-1};

        for (const auto physical_device : physical_devices) {
            if (!wz_device_suitable(physical_device))
                continue;

            VkPhysicalDeviceProperties properties{};
            vkGetPhysicalDeviceProperties(physical_device, &properties);
            const int32_t score = properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 2 : 1;
            if (score > best_score) {
                best_score        = score;
                m_physical_device = physical_device;
                m_queue_family    = find_queue_family(physical_device);
                m_device_name     = properties.deviceName;
            }
        }

        if (m_physical_device == VK_NULL_HANDLE)
            throw std::runtime_error("No Vulkan 1.4 device with graphics, presentation, swapchain, and dynamic-rendering support was found");
    }

    auto create_device() -> void {
        constexpr float               queue_priority{1.0f};
        const VkDeviceQueueCreateInfo queue_info{
            .sType            = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
            .queueFamilyIndex = m_queue_family,
            .queueCount       = 1,
            .pQueuePriorities = &queue_priority,
        };

        const VkPhysicalDeviceVulkan13Features features_13{
            .sType            = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
            .dynamicRendering = VK_TRUE,
        };

        const std::array<const char*, 1> v_extensions{VK_KHR_SWAPCHAIN_EXTENSION_NAME};
        const VkDeviceCreateInfo         create_info{
            .sType                   = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
            .pNext                   = &features_13,
            .queueCreateInfoCount    = 1,
            .pQueueCreateInfos       = &queue_info,
            .enabledExtensionCount   = static_cast<uint32_t>(v_extensions.size()),
            .ppEnabledExtensionNames = v_extensions.data(),
        };
        renderer_detail::check(vkCreateDevice(m_physical_device, &create_info, nullptr, &m_device), "vkCreateDevice");
        vkGetDeviceQueue(m_device, m_queue_family, 0, &m_queue);
    }

    auto choose_surface_format(const std::vector<VkSurfaceFormatKHR>& v_formats) const -> VkSurfaceFormatKHR {
        const auto match = std::ranges::find_if(v_formats, [](const VkSurfaceFormatKHR& format) {
            return format.format == VK_FORMAT_B8G8R8A8_SRGB && format.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
        });
        return match == v_formats.end() ? v_formats.front() : *match;
    }

    auto choose_present_mode(const std::vector<VkPresentModeKHR>& v_modes) const -> VkPresentModeKHR {
        return std::ranges::find(v_modes, VK_PRESENT_MODE_MAILBOX_KHR) == v_modes.end() ? VK_PRESENT_MODE_FIFO_KHR : VK_PRESENT_MODE_MAILBOX_KHR;
    }

    auto choose_extent(const VkSurfaceCapabilitiesKHR& capabilities) const -> VkExtent2D {
        if (capabilities.currentExtent.width != std::numeric_limits<uint32_t>::max())
            return capabilities.currentExtent;

        int width{0};
        int height{0};
        glfwGetFramebufferSize(m_p_window, &width, &height);
        return VkExtent2D{
            .width  = std::clamp(static_cast<uint32_t>(width), capabilities.minImageExtent.width, capabilities.maxImageExtent.width),
            .height = std::clamp(static_cast<uint32_t>(height), capabilities.minImageExtent.height, capabilities.maxImageExtent.height),
        };
    }

    auto create_swapchain() -> void {
        VkSurfaceCapabilitiesKHR capabilities{};
        renderer_detail::check(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(m_physical_device, m_surface, &capabilities),
                               "vkGetPhysicalDeviceSurfaceCapabilitiesKHR");
        const auto formats       = vk_enum(vkGetPhysicalDeviceSurfaceFormatsKHR, m_physical_device, m_surface);
        const auto present_modes = vk_enum(vkGetPhysicalDeviceSurfacePresentModesKHR, m_physical_device, m_surface);
        if (formats.empty() || present_modes.empty())
            throw std::runtime_error("The selected Vulkan device cannot present to this window");

        const auto surface_format = choose_surface_format(formats);
        m_swapchain_format        = surface_format.format;
        m_swapchain_extent        = choose_extent(capabilities);

        uint32_t image_count = capabilities.minImageCount + 1;
        if (capabilities.maxImageCount > 0)
            image_count = std::min(image_count, capabilities.maxImageCount);

        VkCompositeAlphaFlagBitsKHR composite_alpha{VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR};
        if (!(capabilities.supportedCompositeAlpha & composite_alpha))
            composite_alpha = static_cast<VkCompositeAlphaFlagBitsKHR>(capabilities.supportedCompositeAlpha & -capabilities.supportedCompositeAlpha);

        const VkSwapchainCreateInfoKHR create_info{
            .sType            = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
            .surface          = m_surface,
            .minImageCount    = image_count,
            .imageFormat      = surface_format.format,
            .imageColorSpace  = surface_format.colorSpace,
            .imageExtent      = m_swapchain_extent,
            .imageArrayLayers = 1,
            .imageUsage       = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
            .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE,
            .preTransform     = capabilities.currentTransform,
            .compositeAlpha   = composite_alpha,
            .presentMode      = choose_present_mode(present_modes),
            .clipped          = VK_TRUE,
        };
        renderer_detail::check(vkCreateSwapchainKHR(m_device, &create_info, nullptr, &m_swapchain), "vkCreateSwapchainKHR");

        m_v_swapchain_images = vk_enum(vkGetSwapchainImagesKHR, m_device, m_swapchain);
        m_v_swapchain_image_views.reserve(m_v_swapchain_images.size());
        m_v_render_finished.reserve(m_v_swapchain_images.size());

        for (const auto image : m_v_swapchain_images) {
            const VkImageViewCreateInfo view_info{
                .sType    = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                .image    = image,
                .viewType = VK_IMAGE_VIEW_TYPE_2D,
                .format   = m_swapchain_format,
                .subresourceRange =
                    {
                        .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                        .levelCount = 1,
                        .layerCount = 1,
                    },
            };

            VkImageView view{VK_NULL_HANDLE};
            renderer_detail::check(vkCreateImageView(m_device, &view_info, nullptr, &view), "vkCreateImageView");
            m_v_swapchain_image_views.push_back(view);

            const VkSemaphoreCreateInfo semaphore_info{
                .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
            };
            VkSemaphore semaphore{VK_NULL_HANDLE};
            renderer_detail::check(vkCreateSemaphore(m_device, &semaphore_info, nullptr, &semaphore), "vkCreateSemaphore");
            m_v_render_finished.push_back(semaphore);
        }
    }

    auto create_shader_modules() -> void {
        const auto shader_directory = executable_directory() / "shaders";
        m_shader_manager.initialize(m_device);
        m_vertex_shader   = m_shader_manager.load(shader_directory / "simple.vert.hlsl", L"vs_6_7");
        m_fragment_shader = m_shader_manager.load(shader_directory / "simple.frag.hlsl", L"ps_6_7");
    }

    auto create_pipeline_layout() -> void {
        const VkPipelineLayoutCreateInfo create_info{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        };
        renderer_detail::check(vkCreatePipelineLayout(m_device, &create_info, nullptr, &m_pipeline_layout), "vkCreatePipelineLayout");
    }

    auto create_pipeline() -> void {
        const std::array<VkPipelineShaderStageCreateInfo, 2> v_stages{
            VkPipelineShaderStageCreateInfo{
                .sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                .stage  = VK_SHADER_STAGE_VERTEX_BIT,
                .module = m_vertex_shader,
                .pName  = "main",
            },
            VkPipelineShaderStageCreateInfo{
                .sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                .stage  = VK_SHADER_STAGE_FRAGMENT_BIT,
                .module = m_fragment_shader,
                .pName  = "main",
            },
        };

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

        const VkPipelineRenderingCreateInfo rendering_info{
            .sType                   = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
            .colorAttachmentCount    = 1,
            .pColorAttachmentFormats = &m_swapchain_format,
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
        renderer_detail::check(vkCreateGraphicsPipelines(m_device, VK_NULL_HANDLE, 1, &create_info, nullptr, &m_pipeline), "vkCreateGraphicsPipelines");
    }

    auto create_commands() -> void {
        const VkCommandPoolCreateInfo pool_info{
            .sType            = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
            .flags            = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
            .queueFamilyIndex = m_queue_family,
        };
        renderer_detail::check(vkCreateCommandPool(m_device, &pool_info, nullptr, &m_command_pool), "vkCreateCommandPool");

        const VkCommandBufferAllocateInfo allocate_info{
            .sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
            .commandPool        = m_command_pool,
            .level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
            .commandBufferCount = 1,
        };
        renderer_detail::check(vkAllocateCommandBuffers(m_device, &allocate_info, &m_command_buffer), "vkAllocateCommandBuffers");
    }

    auto create_sync_objects() -> void {
        const VkSemaphoreCreateInfo semaphore_info{
            .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
        };
        renderer_detail::check(vkCreateSemaphore(m_device, &semaphore_info, nullptr, &m_image_available), "vkCreateSemaphore");

        const VkFenceCreateInfo fence_info{
            .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,
            .flags = VK_FENCE_CREATE_SIGNALED_BIT,
        };
        renderer_detail::check(vkCreateFence(m_device, &fence_info, nullptr, &m_frame_finished), "vkCreateFence");
    }

    auto record_commands(uint32_t image_index) -> void {
        const VkCommandBufferBeginInfo begin_info{
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
            .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
        };
        renderer_detail::check(vkBeginCommandBuffer(m_command_buffer, &begin_info), "vkBeginCommandBuffer");

        const VkImageMemoryBarrier to_color{
            .sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask       = 0,
            .dstAccessMask       = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            .oldLayout           = VK_IMAGE_LAYOUT_UNDEFINED,
            .newLayout           = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image               = m_v_swapchain_images[image_index],
            .subresourceRange =
                {
                    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                    .levelCount = 1,
                    .layerCount = 1,
                },
        };
        vkCmdPipelineBarrier(
            m_command_buffer,
            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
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
            .imageView   = m_v_swapchain_image_views[image_index],
            .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            .loadOp      = VK_ATTACHMENT_LOAD_OP_CLEAR,
            .storeOp     = VK_ATTACHMENT_STORE_OP_STORE,
            .clearValue  = clear_color,
        };

        const VkRenderingInfo rendering_info{
            .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
            .renderArea =
                {
                    .extent = m_swapchain_extent,
                },
            .layerCount           = 1,
            .colorAttachmentCount = 1,
            .pColorAttachments    = &color_attachment,
        };
        vkCmdBeginRendering(m_command_buffer, &rendering_info);

        const VkViewport viewport{
            .x        = 0.0f,
            .y        = 0.0f,
            .width    = static_cast<float>(m_swapchain_extent.width),
            .height   = static_cast<float>(m_swapchain_extent.height),
            .minDepth = 0.0f,
            .maxDepth = 1.0f,
        };
        const VkRect2D scissor{
            .offset = {.x = 0, .y = 0},
            .extent = m_swapchain_extent,
        };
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
            .image               = m_v_swapchain_images[image_index],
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
    }

    auto draw_frame() -> void {
        renderer_detail::check(vkWaitForFences(m_device, 1, &m_frame_finished, VK_TRUE, UINT64_MAX), "vkWaitForFences");

        uint32_t   image_index{0};
        const auto acquire_result = vkAcquireNextImageKHR(m_device, m_swapchain, UINT64_MAX, m_image_available, VK_NULL_HANDLE, &image_index);
        if (acquire_result == VK_ERROR_OUT_OF_DATE_KHR) {
            recreate_swapchain();
            return;
        }
        if (acquire_result != VK_SUCCESS && acquire_result != VK_SUBOPTIMAL_KHR)
            renderer_detail::check(acquire_result, "vkAcquireNextImageKHR");

        renderer_detail::check(vkResetFences(m_device, 1, &m_frame_finished), "vkResetFences");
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
        renderer_detail::check(vkQueueSubmit(m_queue, 1, &submit_info, m_frame_finished), "vkQueueSubmit");

        const VkPresentInfoKHR present_info{
            .sType              = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
            .waitSemaphoreCount = 1,
            .pWaitSemaphores    = &m_v_render_finished[image_index],
            .swapchainCount     = 1,
            .pSwapchains        = &m_swapchain,
            .pImageIndices      = &image_index,
        };
        const auto present_result = vkQueuePresentKHR(m_queue, &present_info);

        if (present_result == VK_ERROR_OUT_OF_DATE_KHR || present_result == VK_SUBOPTIMAL_KHR || acquire_result == VK_SUBOPTIMAL_KHR ||
            m_wz_framebuffer_resized) {
            m_wz_framebuffer_resized = false;
            recreate_swapchain();
        } else {
            renderer_detail::check(present_result, "vkQueuePresentKHR");
        }
    }

    auto recreate_swapchain() -> void {
        int width{0};
        int height{0};
        glfwGetFramebufferSize(m_p_window, &width, &height);
        while ((width == 0 || height == 0) && !glfwWindowShouldClose(m_p_window)) {
            glfwWaitEvents();
            glfwGetFramebufferSize(m_p_window, &width, &height);
        }
        if (glfwWindowShouldClose(m_p_window))
            return;

        renderer_detail::check(vkDeviceWaitIdle(m_device), "vkDeviceWaitIdle");
        destroy_pipeline();
        destroy_swapchain();
        create_swapchain();
        create_pipeline();
    }

    auto destroy_pipeline() noexcept -> void {
        if (m_pipeline != VK_NULL_HANDLE) {
            vkDestroyPipeline(m_device, m_pipeline, nullptr);
            m_pipeline = VK_NULL_HANDLE;
        }
    }

    auto destroy_swapchain() noexcept -> void {
        for (const auto semaphore : m_v_render_finished)
            vkDestroySemaphore(m_device, semaphore, nullptr);
        m_v_render_finished.clear();

        for (const auto image_view : m_v_swapchain_image_views)
            vkDestroyImageView(m_device, image_view, nullptr);
        m_v_swapchain_image_views.clear();
        m_v_swapchain_images.clear();

        if (m_swapchain != VK_NULL_HANDLE) {
            vkDestroySwapchainKHR(m_device, m_swapchain, nullptr);
            m_swapchain = VK_NULL_HANDLE;
        }
    }

    auto cleanup() noexcept -> void {
        if (m_device != VK_NULL_HANDLE)
            vkDeviceWaitIdle(m_device);

        if (m_frame_finished != VK_NULL_HANDLE)
            vkDestroyFence(m_device, m_frame_finished, nullptr);
        if (m_image_available != VK_NULL_HANDLE)
            vkDestroySemaphore(m_device, m_image_available, nullptr);
        if (m_command_pool != VK_NULL_HANDLE)
            vkDestroyCommandPool(m_device, m_command_pool, nullptr);

        destroy_pipeline();
        if (m_pipeline_layout != VK_NULL_HANDLE)
            vkDestroyPipelineLayout(m_device, m_pipeline_layout, nullptr);
        m_shader_manager.reset();
        m_fragment_shader = VK_NULL_HANDLE;
        m_vertex_shader   = VK_NULL_HANDLE;
        if (m_device != VK_NULL_HANDLE)
            destroy_swapchain();
        if (m_device != VK_NULL_HANDLE)
            vkDestroyDevice(m_device, nullptr);

        if (m_surface != VK_NULL_HANDLE)
            vkDestroySurfaceKHR(m_instance, m_surface, nullptr);
        if (m_debug_messenger != VK_NULL_HANDLE) {
            const auto destroy_debug_messenger =
                reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(vkGetInstanceProcAddr(m_instance, "vkDestroyDebugUtilsMessengerEXT"));
            if (destroy_debug_messenger)
                destroy_debug_messenger(m_instance, m_debug_messenger, nullptr);
        }
        if (m_instance != VK_NULL_HANDLE)
            vkDestroyInstance(m_instance, nullptr);
        if (m_p_window)
            glfwDestroyWindow(m_p_window);
        if (m_wz_glfw_initialized)
            glfwTerminate();
    }
};
