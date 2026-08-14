#pragma once

#include "graphics/gpu_image.hpp"
#include "graphics/render_common.hpp"

#include <vulkan/vulkan.h>

struct render_view_formats {
    VkFormat shadow_depth{VK_FORMAT_D32_SFLOAT};
    // The G-buffer only carries geometric/interpolated attributes plus two small id channels
    // (shading_type_id, material_id) — no material texture is ever sampled during the geometry
    // pass. The resolve pass reads the ids and bindlessly samples the real material textures by
    // material_id, once per visible pixel, instead of once per (possibly overdrawn) G-buffer pixel.
    VkFormat gbuffer_ids{VK_FORMAT_R16G16_UINT};
    VkFormat gbuffer_normal{VK_FORMAT_R16G16B16A16_SFLOAT};
    VkFormat gbuffer_tangent{VK_FORMAT_R16G16B16A16_SFLOAT};
    // Full float, not half: terrain UVs are now chunk-local plus a modulo tile phase, so their
    // precision no longer degrades with distance from world origin. Coarse-LOD faces can still
    // span many repeated tiles within one large chunk, however, and full float preserves smooth
    // interpolation/derivatives across that local range before material sampling in resolve.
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

        constexpr VkExtent2D shadow_extent{2048, 2048};
        for (gpu_image& shadow : m_shadow_depth) {
            shadow = gpu_image::create_2d(
                shadow_extent,
                formats.shadow_depth,
                VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                VK_IMAGE_ASPECT_DEPTH_BIT);
        }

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
        for (gpu_image& shadow : m_shadow_depth)
            shadow.reset();
        m_extent  = {};
        m_formats = {};
    }

    auto view() const noexcept -> render_view {
        return {
            .extent = m_extent,
            .resources =
                {
                            .shadow_depth           = {m_shadow_depth[0].view(), m_shadow_depth[1].view(), m_shadow_depth[2].view()},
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

    auto shadow_depth(std::size_t cascade) noexcept -> gpu_image& {
        return m_shadow_depth[cascade];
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
    VkExtent2D                                                m_extent{};
    render_view_formats                                       m_formats{};
    std::array<gpu_image, k_directional_shadow_cascade_count> m_shadow_depth;
    gpu_image                                                 m_gbuffer_ids;
    gpu_image                                                 m_gbuffer_normal;
    gpu_image                                                 m_gbuffer_tangent;
    gpu_image                                                 m_gbuffer_texcoord;
    gpu_image                                                 m_gbuffer_color;
    gpu_image                                                 m_gbuffer_depth;
    gpu_image                                                 m_post_process_temporary;
};
