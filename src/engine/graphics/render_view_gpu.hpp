#pragma once

#include "engine/graphics/gpu_image.hpp"
#include "engine/graphics/render_common.hpp"

#include <vulkan/vulkan.h>

struct render_view_formats {
    // The G-buffer only carries geometric/interpolated attributes plus two small id channels
    // (shading_type_id, material_id) — no material texture is ever sampled during the geometry
    // pass. The resolve pass reads the ids and bindlessly samples the real material textures by
    // material_id, once per visible pixel, instead of once per (possibly overdrawn) G-buffer pixel.
    VkFormat gbuffer_ids{VK_FORMAT_R16G16_UINT};
    VkFormat gbuffer_normal{VK_FORMAT_R16G16B16A16_SFLOAT};
    VkFormat gbuffer_tangent{VK_FORMAT_R16G16B16A16_SFLOAT};
    // Full float, not half: texcoord is derived from absolute world position (see
    // terrain_mesher.cpp's texcoord_of), so its magnitude scales with how far a surface is from
    // world origin — a large voxel terrain face can need texcoord values in the hundreds. Half-
    // float precision degrades to a step size of ~0.34 at a magnitude of ~350 (11-bit mantissa),
    // which is coarser than the sub-pixel texcoord change the resolve pass needs to sample
    // correctly — every pixel within a ~0.34-wide range collapses to the same stored value, then
    // jumps discretely to the next one, which is exactly a banded/striped sampling artifact. A 1x1
    // placeholder texture never showed this (any texcoord samples the same single texel), which is
    // why it was invisible until a real, non-trivial texture was sampled through this G-buffer
    // round-trip for the first time.
    VkFormat gbuffer_texcoord{VK_FORMAT_R32G32_SFLOAT};
    VkFormat gbuffer_color{VK_FORMAT_R8G8B8A8_UNORM};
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
        m_gbuffer_ids      = gpu_image::create_2d(extent, formats.gbuffer_ids, gbuffer_color_usage, VK_IMAGE_ASPECT_COLOR_BIT);
        m_gbuffer_normal   = gpu_image::create_2d(extent, formats.gbuffer_normal, gbuffer_color_usage, VK_IMAGE_ASPECT_COLOR_BIT);
        m_gbuffer_tangent  = gpu_image::create_2d(extent, formats.gbuffer_tangent, gbuffer_color_usage, VK_IMAGE_ASPECT_COLOR_BIT);
        m_gbuffer_texcoord = gpu_image::create_2d(extent, formats.gbuffer_texcoord, gbuffer_color_usage, VK_IMAGE_ASPECT_COLOR_BIT);
        m_gbuffer_color    = gpu_image::create_2d(extent, formats.gbuffer_color, gbuffer_color_usage, VK_IMAGE_ASPECT_COLOR_BIT);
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
        m_gbuffer_color.reset();
        m_gbuffer_texcoord.reset();
        m_gbuffer_tangent.reset();
        m_gbuffer_normal.reset();
        m_gbuffer_ids.reset();
        m_extent  = {};
        m_formats = {};
    }

    auto view() const noexcept -> render_view {
        return {
            .extent = m_extent,
            .resources =
                {
                            .gbuffer_ids            = m_gbuffer_ids.view(),
                            .gbuffer_normal         = m_gbuffer_normal.view(),
                            .gbuffer_tangent        = m_gbuffer_tangent.view(),
                            .gbuffer_texcoord       = m_gbuffer_texcoord.view(),
                            .gbuffer_color          = m_gbuffer_color.view(),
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

    auto gbuffer_ids() noexcept -> gpu_image& {
        return m_gbuffer_ids;
    }

    auto gbuffer_normal() noexcept -> gpu_image& {
        return m_gbuffer_normal;
    }

    auto gbuffer_tangent() noexcept -> gpu_image& {
        return m_gbuffer_tangent;
    }

    auto gbuffer_texcoord() noexcept -> gpu_image& {
        return m_gbuffer_texcoord;
    }

    auto gbuffer_color() noexcept -> gpu_image& {
        return m_gbuffer_color;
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
    gpu_image           m_gbuffer_ids;
    gpu_image           m_gbuffer_normal;
    gpu_image           m_gbuffer_tangent;
    gpu_image           m_gbuffer_texcoord;
    gpu_image           m_gbuffer_color;
    gpu_image           m_gbuffer_depth;
    gpu_image           m_post_process_temporary;
};
