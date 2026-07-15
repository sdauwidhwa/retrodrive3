#pragma once

#include "engine/device_context.hpp"
#include "engine/vk_obj_raii.hpp"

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
        m_view.reset();
        m_owned_image.reset();
        m_memory.reset();
        m_image    = VK_NULL_HANDLE;
        m_metadata = {};
    }

    auto handle() const noexcept -> VkImage {
        return m_image;
    }

    auto view() const noexcept -> VkImageView {
        return m_view.get();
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
        return !m_owned_image.wz_empty();
    }

private:
    gpu_image(VkImage image, VkImageView view, VkDeviceMemory memory, gpu_image_metadata metadata, bool wz_owns_image) noexcept
        : m_image(image)
        , m_metadata(metadata) {
        const VkDevice device = device_context::instance().device();
        m_view.reset(device, view);
        if (wz_owns_image) {
            m_owned_image.reset(device, image);
            m_memory.reset(device, memory);
        }
    }

    auto move_from(gpu_image& other) noexcept -> void {
        m_image       = std::exchange(other.m_image, VK_NULL_HANDLE);
        m_view        = std::move(other.m_view);
        m_owned_image = std::move(other.m_owned_image);
        m_memory      = std::move(other.m_memory);
        m_metadata    = std::exchange(other.m_metadata, {});
    }

    VkImage            m_image{VK_NULL_HANDLE};
    vk_image_view      m_view;
    vk_image           m_owned_image;
    vk_device_memory   m_memory;
    gpu_image_metadata m_metadata{};
};
