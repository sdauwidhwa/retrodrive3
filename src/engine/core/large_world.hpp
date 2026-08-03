#pragma once

#include <cmath>
#include <limits>

#include <glm/ext/vector_double3.hpp>
#include <glm/ext/vector_float3.hpp>

// Simulation and persistence identify positions in a high-precision world frame. Rendering still
// operates on floats, so each client converts positions relative to a nearby snapped presentation
// origin. Bullet uses a separate physics-owned origin; a camera must never rebase shared
// simulation. Keeping presentation conversion in one value type avoids subtly different casts at
// each render boundary.
struct floating_origin {
    glm::dvec3 position{0.0};
    double     cell_extent{1024.0};

    // Moves the origin only when focus crosses the midpoint between two origin cells. Returns
    // true when presentation caches need rebuilding. Bullet has an independent simulation origin
    // and is never rebased by this camera-owned value. Snapping avoids invalidating presentation
    // state for every tiny camera movement.
    auto update(glm::dvec3 focus) noexcept -> bool {
        if (!(cell_extent > 0.0) || !std::isfinite(cell_extent))
            return false;
        if (!std::isfinite(focus.x) || !std::isfinite(focus.y) || !std::isfinite(focus.z))
            return false;

        const glm::dvec3 next{
            std::round(focus.x / cell_extent) * cell_extent,
            std::round(focus.y / cell_extent) * cell_extent,
            std::round(focus.z / cell_extent) * cell_extent,
        };
        if (!std::isfinite(next.x) || !std::isfinite(next.y) || !std::isfinite(next.z))
            return false;
        if (next == position)
            return false;
        position = next;
        return true;
    }

    auto wz_can_localize(glm::dvec3 world_position) const noexcept -> bool {
        const glm::dvec3 delta = world_position - position;
        constexpr double limit = static_cast<double>(std::numeric_limits<float>::max());
        return std::isfinite(delta.x) && std::isfinite(delta.y) && std::isfinite(delta.z) &&
               std::abs(delta.x) <= limit && std::abs(delta.y) <= limit && std::abs(delta.z) <= limit;
    }

    auto to_local(glm::dvec3 world_position) const noexcept -> glm::vec3 {
        return glm::vec3{world_position - position};
    }

    auto to_world(glm::vec3 local_position) const noexcept -> glm::dvec3 {
        return position + glm::dvec3{local_position};
    }
};
