#pragma once

#include "core/large_world.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

#include <glm/ext/matrix_float4x4.hpp>
#include <glm/ext/matrix_transform.hpp>
#include <glm/ext/vector_float3.hpp>
#include <glm/ext/vector_float4.hpp>
#include <glm/geometric.hpp>

namespace graphics {

// A negative half-extent deliberately means "unbounded". Existing render objects therefore
// remain visible until a mesh producer supplies real local-space bounds.
struct axis_aligned_bounds {
    glm::vec3 center{0.0f};
    glm::vec3 half_extent{-1.0f};

    auto wz_bounded() const noexcept -> bool {
        return half_extent.x >= 0.0f && half_extent.y >= 0.0f && half_extent.z >= 0.0f &&
               std::isfinite(center.x) && std::isfinite(center.y) && std::isfinite(center.z) &&
               std::isfinite(half_extent.x) && std::isfinite(half_extent.y) && std::isfinite(half_extent.z);
    }
};

inline auto wz_world_anchor_localizable(glm::dvec3 world_anchor, glm::dvec3 render_origin) noexcept -> bool {
    floating_origin origin{.position = render_origin};
    return origin.wz_can_localize(world_anchor);
}

// Builds the float transform consumed by shaders and presentation-only debug geometry.
// world_anchor is a high-precision translation; local_to_anchor holds only a small local
// translation plus rotation/scale. This keeps planetary chunk coordinates out of float vertex
// data and matrices until after subtraction of the current render origin.
inline auto world_anchor_to_render(glm::dvec3        world_anchor,
                                   const glm::mat4&  local_to_anchor,
                                   const glm::dvec3& render_origin) noexcept -> glm::mat4 {
    return glm::translate(glm::mat4{1.0f}, glm::vec3{world_anchor - render_origin}) * local_to_anchor;
}

inline auto transform_bounds(const axis_aligned_bounds& local, const glm::mat4& local_to_render) noexcept -> axis_aligned_bounds {
    if (!local.wz_bounded())
        return local;

    for (int column = 0; column < 4; ++column) {
        for (int row = 0; row < 4; ++row) {
            if (!std::isfinite(local_to_render[column][row]))
                return {};
        }
    }

    const glm::vec4 transformed_center = local_to_render * glm::vec4{local.center, 1.0f};
    if (!std::isfinite(transformed_center.x) || !std::isfinite(transformed_center.y) ||
        !std::isfinite(transformed_center.z) || !std::isfinite(transformed_center.w) ||
        std::abs(transformed_center.w) <= std::numeric_limits<float>::epsilon())
        return {};
    glm::mat3 absolute_linear{local_to_render};
    for (int column = 0; column < 3; ++column) {
        for (int row = 0; row < 3; ++row)
            absolute_linear[column][row] = std::abs(absolute_linear[column][row]);
    }
    axis_aligned_bounds result{
        .center      = glm::vec3{transformed_center} / transformed_center.w,
        .half_extent = absolute_linear * local.half_extent,
    };
    return result.wz_bounded() ? result : axis_aligned_bounds{};
}

// Vulkan clip space is -w<=x<=w, -w<=y<=w, and 0<=z<=w. Extracting those six inequalities from the
// current render-space-to-clip matrix works for this engine's reverse-Z projection too; "near" and
// "far" exchange their geometric intuition under reverse-Z, but the half-spaces remain correct.
class view_frustum {
public:
    static auto from_render_to_clip(const glm::mat4& render_to_clip) noexcept -> view_frustum {
        const auto row = [&render_to_clip](int index) noexcept -> glm::vec4 {
            return {
                render_to_clip[0][index],
                render_to_clip[1][index],
                render_to_clip[2][index],
                render_to_clip[3][index],
            };
        };

        const glm::vec4 r0 = row(0);
        const glm::vec4 r1 = row(1);
        const glm::vec4 r2 = row(2);
        const glm::vec4 r3 = row(3);

        view_frustum result;
        result.m_planes = {
            normalized_plane(r3 + r0), // left: x + w >= 0
            normalized_plane(r3 - r0), // right: w - x >= 0
            normalized_plane(r3 + r1), // bottom: y + w >= 0
            normalized_plane(r3 - r1), // top: w - y >= 0
            normalized_plane(r2),      // z >= 0
            normalized_plane(r3 - r2), // w - z >= 0
        };
        return result;
    }

    auto intersects(const axis_aligned_bounds& bounds) const noexcept -> bool {
        if (!bounds.wz_bounded())
            return true;
        for (const glm::vec4& plane : m_planes) {
            const glm::vec3 normal{plane};
            const float     projected_radius = glm::dot(glm::abs(normal), bounds.half_extent);
            if (glm::dot(normal, bounds.center) + plane.w < -projected_radius)
                return false;
        }
        return true;
    }

private:
    static auto normalized_plane(glm::vec4 plane) noexcept -> glm::vec4 {
        const float normal_length = glm::length(glm::vec3{plane});
        return normal_length > 0.0f ? plane / normal_length : glm::vec4{0.0f};
    }

    std::array<glm::vec4, 6> m_planes{};
};
} // namespace graphics
