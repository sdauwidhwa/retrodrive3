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

#include "exception.hpp"
#include "graphics/vk_util.hpp"

#include "graphics/vma.hpp"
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
#include <vulkan/vulkan.h>

namespace graphics {

class device_context {
public:
    static auto instance() -> device_context& {
        static device_context context;
        return context;
    }

    ~device_context() {
        reset();
    }

    device_context(const device_context&)                    = delete;
    auto operator=(const device_context&) -> device_context& = delete;
    device_context(device_context&&)                         = delete;
    auto operator=(device_context&&) -> device_context&      = delete;

    auto initialize(std::vector<const char*> v_required_extensions) -> void {
        if (m_instance != VK_NULL_HANDLE)
            throw engine_exception(engine_error_code::device_context_already_initialized);

        uint32_t loader_version{VK_API_VERSION_1_0};
        check(vkEnumerateInstanceVersion(&loader_version), "vkEnumerateInstanceVersion");
        if (loader_version < VK_API_VERSION_1_4)
            throw engine_exception(engine_error_code::vulkan_loader_version_unsupported);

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
            v_required_extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);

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
            .messageType     = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT,
            .pfnUserCallback = debug_callback,
        };

        const VkInstanceCreateInfo create_info{
            .sType                   = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
            .pNext                   = wz_debug_utils && wz_validation ? &debug_info : nullptr,
            .pApplicationInfo        = &application_info,
            .enabledLayerCount       = static_cast<uint32_t>(v_layers.size()),
            .ppEnabledLayerNames     = v_layers.data(),
            .enabledExtensionCount   = static_cast<uint32_t>(v_required_extensions.size()),
            .ppEnabledExtensionNames = v_required_extensions.data(),
        };
        check(vkCreateInstance(&create_info, nullptr, &m_instance), "vkCreateInstance");

        if (wz_debug_utils) {
            const auto create_debug_messenger =
                reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(vkGetInstanceProcAddr(m_instance, "vkCreateDebugUtilsMessengerEXT"));
            if (create_debug_messenger)
                check(create_debug_messenger(m_instance, &debug_info, nullptr, &m_debug_messenger), "vkCreateDebugUtilsMessengerEXT");
        }
    }

    auto initialize_device(VkSurfaceKHR surface) -> void {
        if (m_instance == VK_NULL_HANDLE)
            throw engine_exception(engine_error_code::device_context_instance_not_initialized);
        if (surface == VK_NULL_HANDLE)
            throw engine_exception(engine_error_code::device_context_surface_missing);
        if (m_device != VK_NULL_HANDLE)
            throw engine_exception(engine_error_code::device_context_device_already_initialized);

        {
            // Choose the best physical device that supports the renderer's baseline Vulkan requirements.
            const auto physical_devices = vk_enum(vkEnumeratePhysicalDevices, m_instance);
            int32_t    best_score{-1};

            for (const auto physical_device : physical_devices) {
                VkPhysicalDeviceProperties properties{};
                vkGetPhysicalDeviceProperties(physical_device, &properties);
                if (properties.apiVersion < VK_API_VERSION_1_4)
                    continue;

                uint32_t queue_family{std::numeric_limits<uint32_t>::max()};
                {
                    // Select the one queue family this context currently needs: graphics plus presentation.
                    const auto queue_families = vk_enum(vkGetPhysicalDeviceQueueFamilyProperties, physical_device);
                    for (uint32_t index = 0; index < queue_families.size(); ++index) {
                        VkBool32 wz_present_supported{VK_FALSE};
                        check(vkGetPhysicalDeviceSurfaceSupportKHR(physical_device, index, surface, &wz_present_supported),
                              "vkGetPhysicalDeviceSurfaceSupportKHR");
                        if ((queue_families[index].queueFlags & VK_QUEUE_GRAPHICS_BIT) && wz_present_supported) {
                            queue_family = index;
                            break;
                        }
                    }
                }
                if (queue_family == std::numeric_limits<uint32_t>::max())
                    continue;

                {
                    // Swapchain support is mandatory for any device that can back a rendered_window.
                    const auto extensions   = vk_enum(vkEnumerateDeviceExtensionProperties, physical_device, nullptr);
                    const bool wz_swapchain = std::ranges::any_of(
                        extensions,
                        [](const VkExtensionProperties& extension) { return std::string_view(extension.extensionName) == VK_KHR_SWAPCHAIN_EXTENSION_NAME; });
                    if (!wz_swapchain)
                        continue;
                }

                {
                    // The renderer records with VK_KHR_dynamic_rendering style entry points and
                    // indexes bindless material texture arrays by a per-pixel material id fetched
                    // from the G-buffer, which needs non-uniform descriptor indexing support.
                    // samplerAnisotropy backs every gpu_texture's mip chain + anisotropic sampler
                    // (see gpu_texture.hpp) — near-universal on real GPUs, safe to require outright
                    // rather than silently falling back to aliasing-prone isotropic filtering.
                    VkPhysicalDeviceVulkan13Features features_13{
                        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
                    };
                    VkPhysicalDeviceVulkan12Features features_12{
                        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
                        .pNext = &features_13,
                    };
                    VkPhysicalDeviceFeatures2 features{
                        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
                        .pNext = &features_12,
                    };
                    vkGetPhysicalDeviceFeatures2(physical_device, &features);
                    if (features_13.dynamicRendering != VK_TRUE)
                        continue;
                    if (features_12.shaderSampledImageArrayNonUniformIndexing != VK_TRUE ||
                        features_12.descriptorBindingPartiallyBound != VK_TRUE ||
                        features_12.descriptorBindingSampledImageUpdateAfterBind != VK_TRUE)
                        continue;
                    if (features.features.samplerAnisotropy != VK_TRUE)
                        continue;
                }

                const int32_t score = properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 2 : 1;
                if (score > best_score) {
                    best_score        = score;
                    m_physical_device = physical_device;
                    m_queue_family    = queue_family;
                    m_device_name     = properties.deviceName;
                }
            }

            if (m_physical_device == VK_NULL_HANDLE)
                throw engine_exception(engine_error_code::no_suitable_vulkan_device);
        }

        {
            // Create the logical device and reserve handles for render/upload queues.
            const auto queue_families = vk_enum(vkGetPhysicalDeviceQueueFamilyProperties, m_physical_device);
            m_queue_count             = std::min(queue_families[m_queue_family].queueCount, 2u);
            if (m_queue_count == 0)
                throw engine_exception(engine_error_code::no_suitable_vulkan_device);

            constexpr std::array<float, 2> queue_priorities{1.0f, 1.0f};
            const VkDeviceQueueCreateInfo  queue_info{
                .sType            = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                .queueFamilyIndex = m_queue_family,
                .queueCount       = m_queue_count,
                .pQueuePriorities = queue_priorities.data(),
            };

            VkPhysicalDeviceVulkan13Features features_13{
                .sType            = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
                .dynamicRendering = VK_TRUE,
            };
            VkPhysicalDeviceVulkan12Features features_12{
                .sType                                        = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
                .shaderSampledImageArrayNonUniformIndexing    = VK_TRUE,
                .descriptorBindingSampledImageUpdateAfterBind = VK_TRUE,
                .descriptorBindingPartiallyBound              = VK_TRUE,
            };
            features_13.pNext = &features_12;

            // Base Vulkan 1.0 features (distinct from the pNext extension-feature chain above) —
            // samplerAnisotropy backs gpu_texture's mipmapped/anisotropic sampler, already
            // confirmed supported during physical device selection above.
            const VkPhysicalDeviceFeatures enabled_features{.samplerAnisotropy = VK_TRUE};

            const std::array<const char*, 1> v_extensions{VK_KHR_SWAPCHAIN_EXTENSION_NAME};
            const VkDeviceCreateInfo         create_info{
                .sType                   = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                .pNext                   = &features_13,
                .queueCreateInfoCount    = 1,
                .pQueueCreateInfos       = &queue_info,
                .enabledExtensionCount   = static_cast<uint32_t>(v_extensions.size()),
                .ppEnabledExtensionNames = v_extensions.data(),
                .pEnabledFeatures        = &enabled_features,
            };
            check(vkCreateDevice(m_physical_device, &create_info, nullptr, &m_device), "vkCreateDevice");
        }
        const VmaAllocatorCreateInfo allocator_info{
            .physicalDevice   = m_physical_device,
            .device           = m_device,
            .instance         = m_instance,
            .vulkanApiVersion = VK_API_VERSION_1_3,
        };
        check(vmaCreateAllocator(&allocator_info, &m_allocator), "vmaCreateAllocator");
    }

    auto reset_device() noexcept -> void {
        if (m_device != VK_NULL_HANDLE) {
            vkDeviceWaitIdle(m_device);
            if (m_allocator != VK_NULL_HANDLE)
                vmaDestroyAllocator(m_allocator);
            vkDestroyDevice(m_device, nullptr);
        }
        m_allocator = VK_NULL_HANDLE;

        m_device          = VK_NULL_HANDLE;
        m_physical_device = VK_NULL_HANDLE;
        m_queue_family    = std::numeric_limits<uint32_t>::max();
        m_queue_count     = 0;
        m_device_name.clear();
    }

    auto reset() noexcept -> void {
        reset_device();

        if (m_debug_messenger != VK_NULL_HANDLE) {
            const auto destroy_debug_messenger =
                reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(vkGetInstanceProcAddr(m_instance, "vkDestroyDebugUtilsMessengerEXT"));
            if (destroy_debug_messenger)
                destroy_debug_messenger(m_instance, m_debug_messenger, nullptr);
            m_debug_messenger = VK_NULL_HANDLE;
        }

        if (m_instance != VK_NULL_HANDLE) {
            vkDestroyInstance(m_instance, nullptr);
            m_instance = VK_NULL_HANDLE;
        }
    }

    auto wait_idle() const -> void {
        if (m_device == VK_NULL_HANDLE)
            throw engine_exception(engine_error_code::device_context_device_not_initialized);
        check(vkDeviceWaitIdle(m_device), "vkDeviceWaitIdle");
    }

    auto wait_idle_noexcept() const noexcept -> void {
        if (m_device != VK_NULL_HANDLE)
            vkDeviceWaitIdle(m_device);
    }

    auto vk_instance() const noexcept -> VkInstance {
        return m_instance;
    }

    auto physical_device() const noexcept -> VkPhysicalDevice {
        return m_physical_device;
    }

    auto device() const noexcept -> VkDevice { return m_device; }

    auto allocator() const noexcept -> VmaAllocator { return m_allocator; }

    auto queue_family() const noexcept -> uint32_t { return m_queue_family; }

    auto queue_count() const noexcept -> uint32_t { return m_queue_count; }

    auto device_name() const noexcept -> std::string_view { return m_device_name; }

    auto wz_instance_initialized() const noexcept -> bool { return m_instance != VK_NULL_HANDLE; }

    auto wz_device_initialized() const noexcept -> bool { return m_device != VK_NULL_HANDLE; }

private:
    static auto check(VkResult result, std::string_view operation) -> void {
        if (result != VK_SUCCESS)
            throw engine_exception(engine_error_code::vulkan_call_failed, std::string(operation));
    }

    static auto debug_callback(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
                               VkDebugUtilsMessageTypeFlagsEXT,
                               const VkDebugUtilsMessengerCallbackDataEXT* p_data,
                               void*) -> VkBool32 {
        if (severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT)
            fmt::print(stderr, "[Vulkan] {}\n", p_data && p_data->pMessage ? p_data->pMessage : "Unknown validation message");
        return VK_FALSE;
    }

    device_context() = default;

    VkInstance               m_instance{VK_NULL_HANDLE};
    VkDebugUtilsMessengerEXT m_debug_messenger{VK_NULL_HANDLE};
    VkPhysicalDevice         m_physical_device{VK_NULL_HANDLE};
    VmaAllocator             m_allocator{VK_NULL_HANDLE};
    VkDevice                 m_device{VK_NULL_HANDLE};
    uint32_t                 m_queue_family{std::numeric_limits<uint32_t>::max()};
    uint32_t                 m_queue_count{0};
    std::string              m_device_name;
};
} // namespace graphics
