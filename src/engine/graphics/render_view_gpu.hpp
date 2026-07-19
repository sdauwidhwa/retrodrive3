#pragma once

#include "engine/graphics/gpu_image.hpp"
#include "engine/graphics/render_common.hpp"

#include <vulkan/vulkan.h>

struct render_view_formats {
    VkFormat gbuffer_albedo{VK_FORMAT_R8G8B8A8_UNORM};
    VkFormat gbuffer_normal{VK_FORMAT_R16G16B16A16_SFLOAT};
    VkFormat gbuffer_material{VK_FORMAT_R8G8B8A8_UNORM};
    VkFormat gbuffer_depth{VK_FORMAT_D32_SFLOAT};
    VkFormat post_process_temporary{VK_FORMAT_R16G16B16A16_SFLOAT};
};

class gpu_render_view {
public:
    gpu_render_view() = default;

    gpu_render_view(const gpu_render_view&)                    = delete;
    auto operator=(const gpu_render_view&) -> gpu_render_view& = delete;
    gpu_render_view(gpu_render_view&&)                         = delete;
    auto operator=(gpu_render_view&&) -> gpu_render_view&      = delete;

    auto create(VkExtent2D extent, render_view_formats formats = {}) -> void {
        reset();

        m_extent  = extent;
        m_formats = formats;

        constexpr VkImageUsageFlags gbuffer_color_usage =
            VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        m_gbuffer_albedo   = gpu_image::create_2d(extent, formats.gbuffer_albedo, gbuffer_color_usage, VK_IMAGE_ASPECT_COLOR_BIT);
        m_gbuffer_normal   = gpu_image::create_2d(extent, formats.gbuffer_normal, gbuffer_color_usage, VK_IMAGE_ASPECT_COLOR_BIT);
        m_gbuffer_material = gpu_image::create_2d(extent, formats.gbuffer_material, gbuffer_color_usage, VK_IMAGE_ASPECT_COLOR_BIT);
        m_gbuffer_depth    = gpu_image::create_2d(
            extent,
            formats.gbuffer_depth,
            VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
            VK_IMAGE_ASPECT_DEPTH_BIT);
        m_post_process_temporary = gpu_image::create_2d(
            extent,
            formats.post_process_temporary,
            VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
            VK_IMAGE_ASPECT_COLOR_BIT);
    }

    auto reset() noexcept -> void {
        m_post_process_temporary.reset();
        m_gbuffer_depth.reset();
        m_gbuffer_material.reset();
        m_gbuffer_normal.reset();
        m_gbuffer_albedo.reset();
        m_extent  = {};
        m_formats = {};
    }

    auto view() const noexcept -> render_view {
        return {
            .extent = m_extent,
            .resources =
                {
                    .gbuffer_albedo         = m_gbuffer_albedo.view(),
                    .gbuffer_normal         = m_gbuffer_normal.view(),
                    .gbuffer_material       = m_gbuffer_material.view(),
                    .gbuffer_depth          = m_gbuffer_depth.view(),
                    .post_process_temporary = m_post_process_temporary.view(),
                },
        };
    }

    auto extent() const noexcept -> VkExtent2D {
        return m_extent;
    }

    auto formats() const noexcept -> render_view_formats {
        return m_formats;
    }

    auto gbuffer_albedo() noexcept -> gpu_image& {
        return m_gbuffer_albedo;
    }

    auto gbuffer_normal() noexcept -> gpu_image& {
        return m_gbuffer_normal;
    }

    auto gbuffer_material() noexcept -> gpu_image& {
        return m_gbuffer_material;
    }

    auto gbuffer_depth() noexcept -> gpu_image& {
        return m_gbuffer_depth;
    }

    auto post_process_temporary() noexcept -> gpu_image& {
        return m_post_process_temporary;
    }

private:
    VkExtent2D          m_extent{};
    render_view_formats m_formats{};
    gpu_image           m_gbuffer_albedo;
    gpu_image           m_gbuffer_normal;
    gpu_image           m_gbuffer_material;
    gpu_image           m_gbuffer_depth;
    gpu_image           m_post_process_temporary;
};
