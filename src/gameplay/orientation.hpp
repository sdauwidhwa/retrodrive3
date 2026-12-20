#pragma once
#include <glm/ext/quaternion_float.hpp>
#include <glm/ext/vector_float3.hpp>

// Views and characters map +Z forward, +Y up and -X right. Gravity holds them upright by its
// alignment: 0 in free space, 1 where gravity is clear, so nothing snaps where it fades.
inline constexpr float k_gravity_alignment_start = 0.5f; // m/s².
inline constexpr float k_gravity_alignment_full  = 2.0f;
inline constexpr float k_view_level_rate         = 4.0f; // Per second at full alignment.
inline constexpr float k_view_pitch_limit        = 1.5f; // Radians from the horizon at full alignment.

[[nodiscard]] auto gravity_alignment(glm::vec3 gravity) -> float;
[[nodiscard]] auto view_toward(glm::vec3 forward, glm::vec3 up) -> glm::quat;
// turn holds yaw (left), pitch (up) and roll (right) in radians. Yaw turns about a blend of the
// view's up and gravity's up; roll fades out and pitch is limited as the alignment grows.
[[nodiscard]] auto turn_view(glm::quat view, glm::vec3 gravity, glm::vec3 turn) -> glm::quat;
// Rolls about the view's forward axis toward gravity's up and eases pitch back inside the limit.
[[nodiscard]] auto level_view(glm::quat view, glm::vec3 gravity, float seconds) -> glm::quat;
// The body under a look: standing along gravity's up and facing the look across the ground. In
// free space the body takes the whole look.
[[nodiscard]] auto stance_from_look(glm::quat look, glm::vec3 gravity) -> glm::quat;
