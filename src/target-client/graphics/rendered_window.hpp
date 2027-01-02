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
#include "graphics/device_context.hpp"
#include "graphics/gpu_image.hpp"
#include "graphics/graphics_settings.hpp"
#include "graphics/vk_obj_raii.hpp"
#include "graphics/vk_util.hpp"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace graphics {

namespace rendered_window_detail {

inline auto check(VkResult result, std::string_view operation) -> void {
    if (result != VK_SUCCESS)
        throw engine_exception(engine_error_code::vulkan_call_failed, std::string(operation));
}

} // namespace rendered_window_detail

class rendered_window {
public:
    rendered_window() = default;

    ~rendered_window() {
        reset();
    }

    rendered_window(const rendered_window&)                    = delete;
    auto operator=(const rendered_window&) -> rendered_window& = delete;
    rendered_window(rendered_window&&)                         = delete;
    auto operator=(rendered_window&&) -> rendered_window&      = delete;

    auto initialize(uint32_t width, uint32_t height, const char* p_title) -> void {
        initialize(width, height, p_title, this, &rendered_window::framebuffer_resize_callback);
    }

    auto initialize(uint32_t width, uint32_t height, const char* p_title, void* p_user_pointer, GLFWframebuffersizefun p_resize_callback) -> void {
        reset();

        if (s_glfw_window_count == 0) {
            if (!glfwInit())
                throw engine_exception(engine_error_code::glfw_initialization_failed);
        }
        ++s_glfw_window_count;
        m_wz_glfw_initialized = true;

        if (!glfwVulkanSupported())
            throw engine_exception(engine_error_code::glfw_vulkan_not_supported);

        glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
        m_p_window = glfwCreateWindow(static_cast<int>(width), static_cast<int>(height), p_title, nullptr, nullptr);
        if (!m_p_window)
            throw engine_exception(engine_error_code::glfw_window_creation_failed);

        glfwSetWindowUserPointer(m_p_window, p_user_pointer);
        glfwSetFramebufferSizeCallback(m_p_window, p_resize_callback);
        refresh_framebuffer_size();
    }

    static auto required_instance_extensions() -> std::vector<const char*> {
        uint32_t     glfw_extension_count{0};
        const char** pp_glfw_extensions = glfwGetRequiredInstanceExtensions(&glfw_extension_count);
        if (!pp_glfw_extensions || glfw_extension_count == 0)
            throw engine_exception(engine_error_code::glfw_required_extensions_unavailable);

        return {pp_glfw_extensions, pp_glfw_extensions + glfw_extension_count};
    }

    auto create_surface() -> void {
        if (!m_p_window)
            throw engine_exception(engine_error_code::window_surface_missing);

        const VkInstance instance = device_context::instance().vk_instance();
        rendered_window_detail::check(glfwCreateWindowSurface(instance, m_p_window, nullptr, m_surface.put(instance)), "glfwCreateWindowSurface");
    }

    auto create_swapchain() -> void {
        reset_swapchain();

        const auto& context         = device_context::instance();
        const auto  physical_device = context.physical_device();
        const auto  device          = context.device();

        VkSurfaceCapabilitiesKHR capabilities{};
        rendered_window_detail::check(
            vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical_device, m_surface.get(), &capabilities),
            "vkGetPhysicalDeviceSurfaceCapabilitiesKHR");
        const auto formats       = vk_enum(vkGetPhysicalDeviceSurfaceFormatsKHR, physical_device, m_surface.get());
        const auto present_modes = vk_enum(vkGetPhysicalDeviceSurfacePresentModesKHR, physical_device, m_surface.get());
        if (formats.empty() || present_modes.empty())
            throw engine_exception(engine_error_code::surface_presentation_unsupported);

        const auto surface_format = [&] {
            // Prefer the common SRGB swapchain format and fall back to the first supported one.
            const auto match = std::ranges::find_if(formats, [](const VkSurfaceFormatKHR& format) {
                return format.format == VK_FORMAT_B8G8R8A8_SRGB && format.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
            });
            return match == formats.end() ? formats.front() : *match;
        }();
        m_format = surface_format.format;
        m_extent = [&] {
            // Use the surface-selected extent when fixed; otherwise clamp the framebuffer size.
            if (capabilities.currentExtent.width != std::numeric_limits<uint32_t>::max())
                return capabilities.currentExtent;

            const auto [width, height] = framebuffer_size();
            return VkExtent2D{
                .width  = std::clamp(static_cast<uint32_t>(width), capabilities.minImageExtent.width, capabilities.maxImageExtent.width),
                .height = std::clamp(static_cast<uint32_t>(height), capabilities.minImageExtent.height, capabilities.maxImageExtent.height),
            };
        }();

        uint32_t image_count = capabilities.minImageCount + 1;
        if (capabilities.maxImageCount > 0)
            image_count = std::min(image_count, capabilities.maxImageCount);

        VkCompositeAlphaFlagBitsKHR composite_alpha{VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR};
        if (!(capabilities.supportedCompositeAlpha & composite_alpha))
            composite_alpha = static_cast<VkCompositeAlphaFlagBitsKHR>(capabilities.supportedCompositeAlpha & -capabilities.supportedCompositeAlpha);

        std::uint32_t supported_vertical_sync_modes{};
        for (const auto mode : k_vertical_sync_modes)
            if (std::ranges::find(present_modes, present_mode_of(mode)) != present_modes.end())
                supported_vertical_sync_modes |= 1u << std::to_underlying(mode);
        m_supported_vertical_sync_modes             = supported_vertical_sync_modes;
        const VkPresentModeKHR         present_mode = wz_vertical_sync_mode_supported(m_vertical_sync_mode) ? present_mode_of(m_vertical_sync_mode) : VK_PRESENT_MODE_FIFO_KHR;
        const VkSwapchainCreateInfoKHR create_info{
            .sType            = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
            .surface          = m_surface.get(),
            .minImageCount    = image_count,
            .imageFormat      = surface_format.format,
            .imageColorSpace  = surface_format.colorSpace,
            .imageExtent      = m_extent,
            .imageArrayLayers = 1,
            .imageUsage       = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
            .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE,
            .preTransform     = capabilities.currentTransform,
            .compositeAlpha   = composite_alpha,
            .presentMode      = present_mode,
            .clipped          = VK_TRUE,
        };
        rendered_window_detail::check(vkCreateSwapchainKHR(device, &create_info, nullptr, m_swapchain.put(device)), "vkCreateSwapchainKHR");

        const auto swapchain_images = vk_enum(vkGetSwapchainImagesKHR, device, m_swapchain.get());
        m_v_images.reserve(swapchain_images.size());

        const gpu_image_metadata metadata{
            .format       = m_format,
            .extent       = m_extent,
            .usage        = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
            .aspect_mask  = VK_IMAGE_ASPECT_COLOR_BIT,
            .mip_levels   = 1,
            .array_layers = 1,
            .layout       = VK_IMAGE_LAYOUT_UNDEFINED,
        };

        for (const auto image : swapchain_images) {
            const VkImageSubresourceRange subresource_range{
                .aspectMask = metadata.aspect_mask,
                .levelCount = metadata.mip_levels,
                .layerCount = metadata.array_layers,
            };

            const VkImageViewCreateInfo view_info{
                .sType            = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                .image            = image,
                .viewType         = VK_IMAGE_VIEW_TYPE_2D,
                .format           = m_format,
                .subresourceRange = subresource_range,
            };

            VkImageView view{VK_NULL_HANDLE};
            rendered_window_detail::check(vkCreateImageView(device, &view_info, nullptr, &view), "vkCreateImageView");
            m_v_images.push_back(gpu_image::borrowed_swapchain_image(image, view, metadata));
        }
    }

    auto reset_swapchain() noexcept -> void {
        m_v_images.clear();

        m_swapchain.reset();
        m_format = VK_FORMAT_UNDEFINED;
        m_extent = {};
    }

    auto reset_surface() noexcept -> void {
        reset_swapchain();
        m_surface.reset();
    }

    auto reset() noexcept -> void {
        reset_surface();

        if (m_p_window)
            glfwDestroyWindow(m_p_window);
        m_p_window      = nullptr;
        m_wz_fullscreen = false;

        if (m_wz_glfw_initialized) {
            if (s_glfw_window_count > 0)
                --s_glfw_window_count;
            if (s_glfw_window_count == 0)
                glfwTerminate();
            m_wz_glfw_initialized = false;
        }
    }

    auto native() const noexcept -> GLFWwindow* {
        return m_p_window;
    }

    auto surface() const noexcept -> VkSurfaceKHR {
        return m_surface.get();
    }

    auto swapchain() const noexcept -> VkSwapchainKHR {
        return m_swapchain.get();
    }

    auto format() const noexcept -> VkFormat {
        return m_format;
    }

    auto extent() const noexcept -> VkExtent2D {
        return m_extent;
    }

    auto image_count() const noexcept -> std::size_t {
        return m_v_images.size();
    }

    auto image(std::size_t index) const -> const gpu_image& {
        return m_v_images.at(index);
    }

    auto image(std::size_t index) -> gpu_image& {
        return m_v_images.at(index);
    }

    // GLFW answers size queries on the main thread only, so the main thread caches the size here
    // for the render thread.
    [[nodiscard]] auto wz_surface_has_area() const -> bool {
        VkSurfaceCapabilitiesKHR capabilities{};
        rendered_window_detail::check(
            vkGetPhysicalDeviceSurfaceCapabilitiesKHR(device_context::instance().physical_device(), m_surface.get(), &capabilities),
            "vkGetPhysicalDeviceSurfaceCapabilitiesKHR");
        return capabilities.currentExtent.width > 0 && capabilities.currentExtent.height > 0;
    }

    auto refresh_framebuffer_size() noexcept -> void {
        int width{0};
        int height{0};
        glfwGetFramebufferSize(m_p_window, &width, &height);
        m_framebuffer_size.store({width, height}, std::memory_order_relaxed);
    }

    auto framebuffer_size() const noexcept -> std::pair<int, int> {
        const auto size = m_framebuffer_size.load(std::memory_order_relaxed);
        return {size.width, size.height};
    }

    auto wz_should_close() const noexcept -> bool {
        return glfwWindowShouldClose(m_p_window);
    }

    // Lets application code (e.g. a menu's Quit button) end the main loop the same way an OS-level
    // close request already does, through wz_should_close() above, rather than needing a second,
    // parallel "quit requested" flag every call site has to remember to check.
    auto request_close() noexcept -> void {
        glfwSetWindowShouldClose(m_p_window, GLFW_TRUE);
    }

    // Main thread only. Leaving windowed fullscreen restores the window's earlier place and size.
    auto set_display_mode(display_mode mode) -> void {
        const bool wz_fullscreen = mode == display_mode::windowed_fullscreen;
        if (!m_p_window || wz_fullscreen == m_wz_fullscreen)
            return;
        if (!wz_fullscreen) {
            glfwSetWindowAttrib(m_p_window, GLFW_DECORATED, GLFW_TRUE);
            glfwSetWindowMonitor(m_p_window, nullptr, m_windowed.x, m_windowed.y, m_windowed.width, m_windowed.height, GLFW_DONT_CARE);
            if (m_windowed.wz_maximized)
                glfwMaximizeWindow(m_p_window);
            m_wz_fullscreen = false;
            return;
        }
        m_windowed.wz_maximized = glfwGetWindowAttrib(m_p_window, GLFW_MAXIMIZED) == GLFW_TRUE;
        if (m_windowed.wz_maximized)
            glfwRestoreWindow(m_p_window);
        glfwGetWindowPos(m_p_window, &m_windowed.x, &m_windowed.y);
        glfwGetWindowSize(m_p_window, &m_windowed.width, &m_windowed.height);
        GLFWmonitor*  p_monitor = glfwGetPrimaryMonitor();
        int           most{-1};
        int           count{};
        GLFWmonitor** pp_monitors = glfwGetMonitors(&count);
        for (int i = 0; i < count; ++i) {
            int x{}, y{};
            glfwGetMonitorPos(pp_monitors[i], &x, &y);
            const GLFWvidmode* p_mode = glfwGetVideoMode(pp_monitors[i]);
            if (!p_mode)
                continue;
            const int overlap = std::max(0, std::min(x + p_mode->width, m_windowed.x + m_windowed.width) - std::max(x, m_windowed.x)) * std::max(0, std::min(y + p_mode->height, m_windowed.y + m_windowed.height) - std::max(y, m_windowed.y));
            if (overlap > most) {
                most      = overlap;
                p_monitor = pp_monitors[i];
            }
        }
        const GLFWvidmode* p_mode = p_monitor ? glfwGetVideoMode(p_monitor) : nullptr;
        if (!p_mode)
            return;
        int x{}, y{};
        glfwGetMonitorPos(p_monitor, &x, &y);
        glfwSetWindowAttrib(m_p_window, GLFW_DECORATED, GLFW_FALSE);
        glfwSetWindowMonitor(m_p_window, nullptr, x, y, p_mode->width, p_mode->height, GLFW_DONT_CARE);
        m_wz_fullscreen = true;
    }

    // Takes effect when the swapchain is next built, which an existing one is marked for.
    auto set_vertical_sync_mode(vertical_sync_mode mode) noexcept -> void {
        if (std::exchange(m_vertical_sync_mode, mode) != mode && m_swapchain.get())
            mark_framebuffer_resized();
    }

    // As of the last swapchain built.
    auto wz_vertical_sync_mode_supported(vertical_sync_mode mode) const noexcept -> bool {
        return (m_supported_vertical_sync_modes.load(std::memory_order_relaxed) >> std::to_underlying(mode)) & 1u;
    }

    auto consume_framebuffer_resized() noexcept -> bool {
        return m_wz_framebuffer_resized.exchange(false);
    }

    auto mark_framebuffer_resized() noexcept -> void {
        m_wz_framebuffer_resized = true;
    }

    static auto poll_events() noexcept -> void {
        glfwPollEvents();
    }

    static auto wait_events_timeout(double seconds) noexcept -> void {
        glfwWaitEventsTimeout(seconds);
    }

    // Wakes the main thread from wait_events_timeout; callable from any thread.
    static auto post_empty_event() noexcept -> void {
        glfwPostEmptyEvent();
    }

private:
    static auto present_mode_of(vertical_sync_mode mode) noexcept -> VkPresentModeKHR {
        switch (mode) {
        case vertical_sync_mode::mailbox:
            return VK_PRESENT_MODE_MAILBOX_KHR;
        case vertical_sync_mode::off:
            return VK_PRESENT_MODE_IMMEDIATE_KHR;
        default:
            return VK_PRESENT_MODE_FIFO_KHR;
        }
    }

    static auto framebuffer_resize_callback(GLFWwindow* p_window, int width, int height) -> void {
        auto* p_rendered_window = static_cast<rendered_window*>(glfwGetWindowUserPointer(p_window));
        if (p_rendered_window) {
            p_rendered_window->m_framebuffer_size.store({width, height}, std::memory_order_relaxed);
            p_rendered_window->m_wz_framebuffer_resized = true;
        }
    }

    struct framebuffer_extent {
        int width, height;
    };
    struct window_placement {
        int  x{}, y{}, width{}, height{};
        bool wz_maximized{};
    };

    inline static uint32_t s_glfw_window_count{0};

    GLFWwindow*                     m_p_window{nullptr};
    bool                            m_wz_glfw_initialized{false};
    bool                            m_wz_fullscreen{false};
    window_placement                m_windowed; // Before windowed fullscreen.
    vertical_sync_mode              m_vertical_sync_mode{vertical_sync_mode::on};
    std::atomic<std::uint32_t>      m_supported_vertical_sync_modes{};
    std::atomic<bool>               m_wz_framebuffer_resized{false};
    std::atomic<framebuffer_extent> m_framebuffer_size{};

    vk_surface   m_surface;
    vk_swapchain m_swapchain;
    VkFormat     m_format{VK_FORMAT_UNDEFINED};
    VkExtent2D   m_extent{};

    std::vector<gpu_image> m_v_images;
};
} // namespace graphics
