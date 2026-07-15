#pragma once

#include "engine/device_context.hpp"

#include <vulkan/vulkan.h>

#include <utility>

struct gpu_image_metadata {
    VkFormat           format{VK_FORMAT_UNDEFINED};
    VkExtent2D         extent{};
    VkImageUsageFlags  usage{};
    VkImageAspectFlags aspect_mask{};
    uint32_t           mip_levels{1};
    uint32_t           array_layers{1};
    VkImageLayout      layout{VK_IMAGE_LAYOUT_UNDEFINED};
};

class gpu_image {
public:
    gpu_image() = default;

    ~gpu_image() {
        reset();
    }

    gpu_image(const gpu_image&)                    = delete;
    auto operator=(const gpu_image&) -> gpu_image& = delete;

    gpu_image(gpu_image&& other) noexcept {
        move_from(other);
    }

    auto operator=(gpu_image&& other) noexcept -> gpu_image& {
        if (this != &other) {
            reset();
            move_from(other);
        }
        return *this;
    }

    static auto borrowed_swapchain_image(VkImage image, VkImageView view, gpu_image_metadata metadata) noexcept -> gpu_image {
        return gpu_image(image, view, VK_NULL_HANDLE, metadata, false);
    }

    static auto owned(VkImage image, VkImageView view, VkDeviceMemory memory, gpu_image_metadata metadata) noexcept -> gpu_image {
        return gpu_image(image, view, memory, metadata, true);
    }

    auto reset() noexcept -> void {
        const bool wz_has_resource = m_view != VK_NULL_HANDLE || (m_wz_owns_image && (m_image != VK_NULL_HANDLE || m_memory != VK_NULL_HANDLE));
        if (wz_has_resource) {
            const VkDevice device = device_context::instance().device();
            if (device != VK_NULL_HANDLE) {
                if (m_view != VK_NULL_HANDLE)
                    vkDestroyImageView(device, m_view, nullptr);
                if (m_wz_owns_image && m_image != VK_NULL_HANDLE)
                    vkDestroyImage(device, m_image, nullptr);
                if (m_wz_owns_image && m_memory != VK_NULL_HANDLE)
                    vkFreeMemory(device, m_memory, nullptr);
            }
        }

        m_image         = VK_NULL_HANDLE;
        m_view          = VK_NULL_HANDLE;
        m_memory        = VK_NULL_HANDLE;
        m_metadata      = {};
        m_wz_owns_image = false;
    }

    auto handle() const noexcept -> VkImage {
        return m_image;
    }

    auto view() const noexcept -> VkImageView {
        return m_view;
    }

    auto metadata() const noexcept -> const gpu_image_metadata& {
        return m_metadata;
    }

    auto format() const noexcept -> VkFormat {
        return m_metadata.format;
    }

    auto extent() const noexcept -> VkExtent2D {
        return m_metadata.extent;
    }

    auto get_layout() const noexcept -> VkImageLayout {
        return m_metadata.layout;
    }

    auto set_layout(VkImageLayout layout) noexcept -> void {
        m_metadata.layout = layout;
    }

    auto wz_empty() const noexcept -> bool {
        return m_image == VK_NULL_HANDLE;
    }

    auto wz_owns_image() const noexcept -> bool {
        return m_wz_owns_image;
    }

private:
    gpu_image(VkImage image, VkImageView view, VkDeviceMemory memory, gpu_image_metadata metadata, bool wz_owns_image) noexcept
        : m_image(image)
        , m_view(view)
        , m_memory(memory)
        , m_metadata(metadata)
        , m_wz_owns_image(wz_owns_image) {}

    auto move_from(gpu_image& other) noexcept -> void {
        m_image         = std::exchange(other.m_image, VK_NULL_HANDLE);
        m_view          = std::exchange(other.m_view, VK_NULL_HANDLE);
        m_memory        = std::exchange(other.m_memory, VK_NULL_HANDLE);
        m_metadata      = std::exchange(other.m_metadata, {});
        m_wz_owns_image = std::exchange(other.m_wz_owns_image, false);
    }

    VkImage            m_image{VK_NULL_HANDLE};
    VkImageView        m_view{VK_NULL_HANDLE};
    VkDeviceMemory     m_memory{VK_NULL_HANDLE};
    gpu_image_metadata m_metadata{};
    bool               m_wz_owns_image{false};
};
