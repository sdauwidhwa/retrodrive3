#pragma once

#include "exception.hpp"
#include "graphics/device_context.hpp"
#include "graphics/vk_obj_raii.hpp"
#include "graphics/vk_util.hpp"

#include <vulkan/vulkan.h>

#include <utility>

namespace graphics {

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

    static auto create_2d(VkExtent2D extent, VkFormat format, VkImageUsageFlags usage, VkImageAspectFlags aspect_mask) -> gpu_image {
        if (extent.width == 0 || extent.height == 0 || format == VK_FORMAT_UNDEFINED || usage == 0 || aspect_mask == 0)
            throw engine_exception(engine_error_code::vulkan_call_failed, "gpu_image::create_2d");

        const VkDevice          device = device_context::instance().device();
        const VkImageCreateInfo image_info{
            .sType         = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
            .imageType     = VK_IMAGE_TYPE_2D,
            .format        = format,
            .extent        = {.width = extent.width, .height = extent.height, .depth = 1},
            .mipLevels     = 1,
            .arrayLayers   = 1,
            .samples       = VK_SAMPLE_COUNT_1_BIT,
            .tiling        = VK_IMAGE_TILING_OPTIMAL,
            .usage         = usage,
            .sharingMode   = VK_SHARING_MODE_EXCLUSIVE,
            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        };

        vk_image image;
        throw_if_vk_fail(vkCreateImage(device, &image_info, nullptr, image.put(device)), "vkCreateImage");

        VkMemoryRequirements requirements{};
        vkGetImageMemoryRequirements(device, image.get(), &requirements);
        const VkMemoryAllocateInfo allocate_info{
            .sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
            .allocationSize  = requirements.size,
            .memoryTypeIndex = vk_find_memory_type(
                device_context::instance().physical_device(),
                requirements.memoryTypeBits,
                VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT),
        };
        vk_device_memory memory;
        throw_if_vk_fail(vkAllocateMemory(device, &allocate_info, nullptr, memory.put(device)), "vkAllocateMemory");
        throw_if_vk_fail(vkBindImageMemory(device, image.get(), memory.get(), 0), "vkBindImageMemory");

        const VkImageSubresourceRange subresource_range{
            .aspectMask = aspect_mask,
            .levelCount = 1,
            .layerCount = 1,
        };
        const VkImageViewCreateInfo view_info{
            .sType            = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
            .image            = image.get(),
            .viewType         = VK_IMAGE_VIEW_TYPE_2D,
            .format           = format,
            .subresourceRange = subresource_range,
        };
        vk_image_view view;
        throw_if_vk_fail(vkCreateImageView(device, &view_info, nullptr, view.put(device)), "vkCreateImageView");

        const gpu_image_metadata metadata{
            .format       = format,
            .extent       = extent,
            .usage        = usage,
            .aspect_mask  = aspect_mask,
            .mip_levels   = 1,
            .array_layers = 1,
            .layout       = VK_IMAGE_LAYOUT_UNDEFINED,
        };
        return owned(image.release(), view.release(), memory.release(), metadata);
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
} // namespace graphics
