#pragma once

#include <cmath>

#include <glm/ext/matrix_float4x4.hpp>
#include <glm/ext/matrix_transform.hpp>
#include <glm/ext/vector_double3.hpp>
#include <glm/ext/vector_float3.hpp>

// A viewpoint + lens, decoupled from render_view (the GPU resource bundle it renders into) and
// render_scene (the object list it renders). render_submit_desc carries render_origin_world,
// render_to_clip, and camera_render_position separately so a camera, view, and scene can be paired
// independently at render time, including two views of one scene with different nearby origins. A
// shadow-casting light's projection is the same viewpoint-to-projection problem and is expected to
// reuse this shape rather than introduce separate projection math when shadows arrive.
struct camera_info {
    // High-precision world coordinates. Conversion to float happens only after subtracting a
    // nearby floating origin in render_to_clip()/position_relative_to(), so a planetary-scale
    // camera never feeds large absolute values into glm::lookAt or the shaders.
    glm::dvec3 position{0.0, 0.0, 0.0};
    glm::dvec3 target{0.0, 0.0, 0.0};
    glm::vec3  up{0.0f, 1.0f, 0.0f};

    float fov_y{1.0471975512f}; // ~60 degrees
    float near_z{0.1f};
    // Reverse-Z keeps depth precision stable across this large range. The terrain's coarsest LOD
    // is responsible for filling the distant horizon; fog limits contrast rather than clipping it.
    float far_z{500000.0f};

    // Right-handed reverse-Z projection composed with a standard lookAt view — viewport state
    // (not this matrix) handles screen-space Y, see renderer.hpp's negative-viewport-height
    // convention. `aspect` is the target render surface's width/height.
    auto render_to_clip(float aspect, glm::dvec3 render_origin) const noexcept -> glm::mat4 {
        glm::mat4   projection{0.0f};
        const float tan_half_fov = std::tan(fov_y * 0.5f);

        projection[0][0] = 1.0f / (aspect * tan_half_fov);
        projection[1][1] = 1.0f / tan_half_fov;
        projection[2][2] = near_z / (far_z - near_z);
        projection[2][3] = -1.0f;
        projection[3][2] = (far_z * near_z) / (far_z - near_z);

        const glm::vec3 local_position{position - render_origin};
        const glm::vec3 local_target{target - render_origin};
        return projection * glm::lookAt(local_position, local_target, up);
    }

    auto position_relative_to(glm::dvec3 render_origin) const noexcept -> glm::vec3 {
        return glm::vec3{position - render_origin};
    }
};
