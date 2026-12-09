#pragma once

#include "exception.hpp"
#include "graphics/command_list.hpp"
#include "graphics/device_context.hpp"
#include "graphics/gpu_buffer.hpp"
#include "graphics/gpu_image.hpp"
#include "graphics/gpu_queue.hpp"
#include "graphics/render_common.hpp"
#include "graphics/vk_obj_raii.hpp"
#include "graphics/vk_util.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>
#include <vulkan/vulkan.h>

namespace graphics {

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

    // filter picks both the sampler's mag/min filter and its mipmap mode, baked into this texture's
    // own sampler at creation time — every gpu_texture owns its sampler outright, never a
    // shared/pooled one, so different textures are free to pick different filtering (e.g.
    // VK_FILTER_NEAREST for a crisp, unfiltered bitmap atlas) without affecting each other.
    //
    // mip_levels is the full chain, base level (mip 0) first, already generated and sized by the
    // caller (see cpu_image::generate_mip_chain) — this function only uploads what it's given, it
    // never generates smaller levels itself. Mip generation lives on the CPU side deliberately: a
    // naive GPU-blit chain can't be trusted for content where averaging four texels and forgetting
    // to renormalize is wrong (a normal map's texels are unit vectors) — generating each level from
    // an already-correctly-downsampled source instead (e.g. a fresh Sobel pass per albedo mip
    // rather than blitting one high-res normal map down) is correct by construction. A
    // single-element span is exactly the old single-mip behavior (every flat-color placeholder
    // material's 1x1 fallback textures still pass one).
    auto create_2d_rgba8_blocking(
        std::span<const texture_rgba8_desc> mip_levels,
        gpu_queue                           upload_queue,
        VkFilter                            filter = VK_FILTER_LINEAR)
        -> void {
        if (mip_levels.empty() || mip_levels.front().width == 0 || mip_levels.front().height == 0)
            throw engine_exception(engine_error_code::vulkan_call_failed, "gpu_texture::create_2d_rgba8_blocking");
        if (!upload_queue.wz_valid())
            throw engine_exception(engine_error_code::vulkan_call_failed, "gpu_texture::create_2d_rgba8_blocking");
        for (const texture_rgba8_desc& level : mip_levels) {
            if (level.width == 0 || level.height == 0 || level.pixels.size_bytes() != static_cast<std::size_t>(level.width) * level.height * 4)
                throw engine_exception(engine_error_code::vulkan_call_failed, "gpu_texture::create_2d_rgba8_blocking");
        }

        reset();

        const std::uint32_t width     = mip_levels.front().width;
        const std::uint32_t height    = mip_levels.front().height;
        const std::uint32_t mip_count = static_cast<std::uint32_t>(mip_levels.size());

        // One staging buffer holding every level back-to-back, uploaded in a single multi-region
        // copy below rather than one command per level.
        std::vector<VkDeviceSize> level_offsets(mip_levels.size());
        VkDeviceSize              total_bytes = 0;
        for (std::size_t i = 0; i < mip_levels.size(); ++i) {
            level_offsets[i]  = total_bytes;
            total_bytes      += static_cast<VkDeviceSize>(mip_levels[i].pixels.size_bytes());
        }

        gpu_buffer staging;
        staging.create(total_bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        for (std::size_t i = 0; i < mip_levels.size(); ++i)
            staging.upload_blocking(mip_levels[i].pixels, level_offsets[i]);

        const VkDevice          device = device_context::instance().device();
        const VkImageCreateInfo image_info{
            .sType         = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
            .imageType     = VK_IMAGE_TYPE_2D,
            .format        = k_format,
            .extent        = {.width = width, .height = height, .depth = 1},
            .mipLevels     = mip_count,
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

        const VkImageSubresourceRange full_range{
            .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
            .levelCount = mip_count,
            .layerCount = 1,
        };
        const VkImageViewCreateInfo view_info{
            .sType            = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
            .image            = image,
            .viewType         = VK_IMAGE_VIEW_TYPE_2D,
            .format           = k_format,
            .subresourceRange = full_range,
        };

        VkImageView view{VK_NULL_HANDLE};
        throw_if_vk_fail(vkCreateImageView(device, &view_info, nullptr, &view), "vkCreateImageView");

        const gpu_image_metadata metadata{
            .format       = k_format,
            .extent       = {.width = width, .height = height},
            .usage        = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
            .aspect_mask  = VK_IMAGE_ASPECT_COLOR_BIT,
            .mip_levels   = mip_count,
            .array_layers = 1,
            .layout       = VK_IMAGE_LAYOUT_UNDEFINED,
        };
        m_image = gpu_image::owned(image, view, memory, metadata);

        {
            // Copy every already-generated level from the staging buffer in one multi-region copy,
            // then leave the whole chain shader-readable — no blitting, the caller supplied every
            // level's pixels already (see the function comment above for why).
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
                .subresourceRange    = full_range,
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

            std::vector<VkBufferImageCopy> copy_regions(mip_levels.size());
            for (std::uint32_t mip = 0; mip < mip_count; ++mip) {
                copy_regions[mip] = VkBufferImageCopy{
                    .bufferOffset     = level_offsets[mip],
                    .imageSubresource = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .mipLevel = mip,                  .layerCount = 1},
                    .imageExtent      = {.width = mip_levels[mip].width,          .height = mip_levels[mip].height, .depth = 1     },
                };
            }
            vkCmdCopyBufferToImage(
                command_buffer,
                staging.handle(),
                m_image.handle(),
                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                static_cast<std::uint32_t>(copy_regions.size()),
                copy_regions.data());

            const VkImageMemoryBarrier to_shader{
                .sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                .srcAccessMask       = VK_ACCESS_TRANSFER_WRITE_BIT,
                .dstAccessMask       = VK_ACCESS_SHADER_READ_BIT,
                .oldLayout           = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                .newLayout           = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image               = m_image.handle(),
                .subresourceRange    = full_range,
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
            // Create the sampler paired with this 2D RGBA texture. Anisotropic filtering is what
            // actually fixes grazing-angle minification (a large flat face viewed edge-on, common
            // on a curved macro-scale surface) — mipmapping alone only picks a coarser
            // *isotropic* level, which still blurs/aliases when the sampled footprint is a long
            // thin ellipse rather than a square.
            const VkSamplerMipmapMode mipmap_mode =
                filter == VK_FILTER_NEAREST ? VK_SAMPLER_MIPMAP_MODE_NEAREST : VK_SAMPLER_MIPMAP_MODE_LINEAR;
            VkPhysicalDeviceProperties device_properties{};
            vkGetPhysicalDeviceProperties(device_context::instance().physical_device(), &device_properties);
            const VkSamplerCreateInfo sampler_info{
                .sType                   = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
                .magFilter               = filter,
                .minFilter               = filter,
                .mipmapMode              = mipmap_mode,
                .addressModeU            = VK_SAMPLER_ADDRESS_MODE_REPEAT,
                .addressModeV            = VK_SAMPLER_ADDRESS_MODE_REPEAT,
                .addressModeW            = VK_SAMPLER_ADDRESS_MODE_REPEAT,
                .anisotropyEnable        = VK_TRUE,
                .maxAnisotropy           = std::min(16.0f, device_properties.limits.maxSamplerAnisotropy),
                .maxLod                  = static_cast<float>(mip_count),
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
} // namespace graphics
