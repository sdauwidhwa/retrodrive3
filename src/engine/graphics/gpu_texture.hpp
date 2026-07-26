#pragma once

#include "engine/exception.hpp"
#include "engine/graphics/command_list.hpp"
#include "engine/graphics/device_context.hpp"
#include "engine/graphics/gpu_buffer.hpp"
#include "engine/graphics/gpu_image.hpp"
#include "engine/graphics/gpu_queue.hpp"
#include "engine/graphics/vk_obj_raii.hpp"
#include "engine/graphics/vk_util.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <vulkan/vulkan.h>

class gpu_texture {
public:
    gpu_texture() = default;

    ~gpu_texture() {
        reset();
    }

    gpu_texture(const gpu_texture&)                    = delete;
    auto operator=(const gpu_texture&) -> gpu_texture& = delete;

    gpu_texture(gpu_texture&& other) noexcept {
        move_from(other);
    }

    auto operator=(gpu_texture&& other) noexcept -> gpu_texture& {
        if (this != &other) {
            reset();
            move_from(other);
        }
        return *this;
    }

    // filter picks both the sampler's mag/min filter and its (currently moot, since mipLevels is
    // always 1 here) mipmap mode, baked into this texture's own sampler at creation time — every
    // gpu_texture owns its sampler outright, never a shared/pooled one, so different textures are
    // free to pick different filtering (e.g. VK_FILTER_NEAREST for a crisp, unfiltered bitmap
    // atlas) without affecting each other.
    auto create_2d_rgba8_blocking(
        std::uint32_t              width,
        std::uint32_t              height,
        std::span<const std::byte> pixels,
        gpu_queue                  upload_queue,
        VkFilter                   filter = VK_FILTER_LINEAR)
        -> void {
        if (width == 0 || height == 0 || pixels.size_bytes() != static_cast<std::size_t>(width) * height * 4)
            throw engine_exception(engine_error_code::vulkan_call_failed, "gpu_texture::create_2d_rgba8_blocking");
        if (!upload_queue.wz_valid())
            throw engine_exception(engine_error_code::vulkan_call_failed, "gpu_texture::create_2d_rgba8_blocking");

        reset();

        gpu_buffer staging;
        staging.create(
            pixels.size_bytes(),
            VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        staging.upload_blocking(pixels);

        const VkDevice          device = device_context::instance().device();
        const VkImageCreateInfo image_info{
            .sType         = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
            .imageType     = VK_IMAGE_TYPE_2D,
            .format        = k_format,
            .extent        = {.width = width, .height = height, .depth = 1},
            .mipLevels     = 1,
            .arrayLayers   = 1,
            .samples       = VK_SAMPLE_COUNT_1_BIT,
            .tiling        = VK_IMAGE_TILING_OPTIMAL,
            .usage         = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
            .sharingMode   = VK_SHARING_MODE_EXCLUSIVE,
            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        };

        VkImage image{VK_NULL_HANDLE};
        throw_if_vk_fail(vkCreateImage(device, &image_info, nullptr, &image), "vkCreateImage");

        VkMemoryRequirements requirements{};
        vkGetImageMemoryRequirements(device, image, &requirements);
        const VkMemoryAllocateInfo allocate_info{
            .sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
            .allocationSize  = requirements.size,
            .memoryTypeIndex = vk_find_memory_type(
                device_context::instance().physical_device(),
                requirements.memoryTypeBits,
                VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT),
        };

        VkDeviceMemory memory{VK_NULL_HANDLE};
        throw_if_vk_fail(vkAllocateMemory(device, &allocate_info, nullptr, &memory), "vkAllocateMemory");
        throw_if_vk_fail(vkBindImageMemory(device, image, memory, 0), "vkBindImageMemory");

        const VkImageSubresourceRange subresource_range{
            .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
            .levelCount = 1,
            .layerCount = 1,
        };
        const VkImageViewCreateInfo view_info{
            .sType            = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
            .image            = image,
            .viewType         = VK_IMAGE_VIEW_TYPE_2D,
            .format           = k_format,
            .subresourceRange = subresource_range,
        };

        VkImageView view{VK_NULL_HANDLE};
        throw_if_vk_fail(vkCreateImageView(device, &view_info, nullptr, &view), "vkCreateImageView");

        const gpu_image_metadata metadata{
            .format       = k_format,
            .extent       = {.width = width, .height = height},
            .usage        = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
            .aspect_mask  = VK_IMAGE_ASPECT_COLOR_BIT,
            .mip_levels   = 1,
            .array_layers = 1,
            .layout       = VK_IMAGE_LAYOUT_UNDEFINED,
        };
        m_image = gpu_image::owned(image, view, memory, metadata);

        {
            // Copy the staging pixels and leave the image shader-readable for texture sampling.
            command_list list;
            list.create(upload_queue.family, VK_COMMAND_POOL_CREATE_TRANSIENT_BIT);

            const VkCommandBuffer          command_buffer = list.get();
            const VkCommandBufferBeginInfo begin_info{
                .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
            };
            throw_if_vk_fail(vkBeginCommandBuffer(command_buffer, &begin_info), "vkBeginCommandBuffer");

            const VkImageMemoryBarrier to_transfer{
                .sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                .dstAccessMask       = VK_ACCESS_TRANSFER_WRITE_BIT,
                .oldLayout           = VK_IMAGE_LAYOUT_UNDEFINED,
                .newLayout           = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image               = m_image.handle(),
                .subresourceRange    = subresource_range,
            };
            vkCmdPipelineBarrier(
                command_buffer,
                VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT,
                0,
                0,
                nullptr,
                0,
                nullptr,
                1,
                &to_transfer);

            const VkBufferImageCopy copy_region{
                .imageSubresource = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .layerCount = 1},
                .imageExtent      = {.width = width, .height = height, .depth = 1},
            };
            vkCmdCopyBufferToImage(command_buffer, staging.handle(), m_image.handle(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy_region);

            const VkImageMemoryBarrier to_shader{
                .sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                .srcAccessMask       = VK_ACCESS_TRANSFER_WRITE_BIT,
                .dstAccessMask       = VK_ACCESS_SHADER_READ_BIT,
                .oldLayout           = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                .newLayout           = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image               = m_image.handle(),
                .subresourceRange    = subresource_range,
            };
            vkCmdPipelineBarrier(
                command_buffer,
                VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                0,
                0,
                nullptr,
                0,
                nullptr,
                1,
                &to_shader);

            throw_if_vk_fail(vkEndCommandBuffer(command_buffer), "vkEndCommandBuffer");

            const VkSubmitInfo submit_info{
                .sType              = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                .commandBufferCount = 1,
                .pCommandBuffers    = &command_buffer,
            };
            throw_if_vk_fail(vkQueueSubmit(upload_queue.handle, 1, &submit_info, VK_NULL_HANDLE), "vkQueueSubmit");
            throw_if_vk_fail(vkQueueWaitIdle(upload_queue.handle), "vkQueueWaitIdle");

            m_image.set_layout(VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        }
        {
            // Create the sampler paired with this 2D RGBA texture.
            const VkSamplerMipmapMode mipmap_mode =
                filter == VK_FILTER_NEAREST ? VK_SAMPLER_MIPMAP_MODE_NEAREST : VK_SAMPLER_MIPMAP_MODE_LINEAR;
            const VkSamplerCreateInfo sampler_info{
                .sType                   = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
                .magFilter               = filter,
                .minFilter               = filter,
                .mipmapMode              = mipmap_mode,
                .addressModeU            = VK_SAMPLER_ADDRESS_MODE_REPEAT,
                .addressModeV            = VK_SAMPLER_ADDRESS_MODE_REPEAT,
                .addressModeW            = VK_SAMPLER_ADDRESS_MODE_REPEAT,
                .maxAnisotropy           = 1.0f,
                .borderColor             = VK_BORDER_COLOR_INT_OPAQUE_BLACK,
                .unnormalizedCoordinates = VK_FALSE,
            };
            throw_if_vk_fail(vkCreateSampler(device, &sampler_info, nullptr, m_sampler.put(device)), "vkCreateSampler");
        }
    }

    auto reset() noexcept -> void {
        m_sampler.reset();
        m_image.reset();
    }

    auto image_view() const noexcept -> VkImageView {
        return m_image.view();
    }

    auto sampler() const noexcept -> VkSampler {
        return m_sampler.get();
    }

    auto layout() const noexcept -> VkImageLayout {
        return m_image.get_layout();
    }

    auto wz_empty() const noexcept -> bool {
        return m_image.wz_empty();
    }

private:
    static constexpr VkFormat k_format{VK_FORMAT_R8G8B8A8_UNORM};

    auto move_from(gpu_texture& other) noexcept -> void {
        m_image   = std::move(other.m_image);
        m_sampler = std::move(other.m_sampler);
    }

    gpu_image  m_image;
    vk_sampler m_sampler;
};
