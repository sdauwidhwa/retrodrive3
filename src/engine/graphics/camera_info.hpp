#pragma once

#include <cmath>

#include <glm/ext/matrix_float4x4.hpp>
#include <glm/ext/matrix_transform.hpp>
#include <glm/ext/vector_float3.hpp>

// A viewpoint + lens, decoupled from render_view (the GPU resource bundle it's rendered into) and
// from render_scene (the object list it renders) — render_submit_desc takes world_to_clip/
// camera_world_position as loose fields precisely so a camera, a view, and a scene can all be
// paired up independently at render time, matching this renderer's stated ability to stack
// multiple views (e.g. an inventory-preview view alongside the main game view). A shadow-casting
// light's projection is the same shape of problem (a viewpoint -> projection matrix), so it's
// expected to reuse this same struct rather than inventing separate light-projection math once
// shadow rendering exists.
struct camera_info {
    glm::vec3 position{0.0f, 0.0f, 0.0f};
    glm::vec3 target{0.0f, 0.0f, 0.0f};
    glm::vec3 up{0.0f, 1.0f, 0.0f};

    float fov_y{1.0471975512f}; // ~60 degrees
    float near_z{0.1f};
    float far_z{100.0f};

    // Right-handed reverse-Z projection composed with a standard lookAt view — viewport state
    // (not this matrix) handles screen-space Y, see renderer.hpp's negative-viewport-height
    // convention. `aspect` is the target render surface's width/height.
    auto world_to_clip(float aspect) const noexcept -> glm::mat4 {
        glm::mat4   projection{0.0f};
        const float tan_half_fov = std::tan(fov_y * 0.5f);

        projection[0][0] = 1.0f / (aspect * tan_half_fov);
        projection[1][1] = 1.0f / tan_half_fov;
        projection[2][2] = near_z / (far_z - near_z);
        projection[2][3] = -1.0f;
        projection[3][2] = (far_z * near_z) / (far_z - near_z);

        return projection * glm::lookAt(position, target, up);
    }
};
