#include "gameplay/orientation.hpp"
#include "utils/deterministic_math.hpp"
#include <algorithm>
#include <cmath>
#include <glm/common.hpp>
#include <glm/ext/quaternion_trigonometric.hpp>
#include <glm/geometric.hpp>
#include <glm/gtc/quaternion.hpp>

namespace {
constexpr glm::vec3 k_forward{0, 0, 1}, k_up{0, 1, 0};

auto up_of(glm::vec3 gravity) -> glm::vec3 {
    const float strength = glm::length(gravity);
    return strength > 1e-6f ? -gravity / strength : glm::vec3{};
}

// Beyond the reach of asin, so a view with no alignment is never limited.
auto pitch_limit(float alignment) -> float { return glm::mix(2.0f, k_view_pitch_limit, alignment); }
}

auto gravity_alignment(glm::vec3 gravity) -> float {
    const float t = std::clamp((glm::length(gravity) - k_gravity_alignment_start) / (k_gravity_alignment_full - k_gravity_alignment_start), 0.0f, 1.0f);
    return t * t * (3 - 2 * t);
}

auto view_toward(glm::vec3 forward, glm::vec3 up) -> glm::quat {
    const auto z = glm::normalize(forward);
    auto       x = glm::cross(up, z);
    if (glm::length(x) < 1e-4f)
        x = glm::cross(std::abs(z.y) < 0.9f ? k_up : glm::vec3{1, 0, 0}, z);
    x = glm::normalize(x);
    return glm::normalize(glm::quat_cast(glm::mat3{x, glm::cross(z, x), z}));
}

auto turn_view(glm::quat view, glm::vec3 gravity, glm::vec3 turn) -> glm::quat {
    const float alignment = gravity_alignment(gravity);
    const auto  up        = up_of(gravity);
    auto        axis      = glm::mix(view * k_up, up, alignment);
    if (glm::length(axis) < 1e-4f)
        axis = view * k_up;
    view        = deterministic_math::angle_axis(turn.x, glm::normalize(axis)) * view;
    float pitch = turn.y;
    if (alignment > 0 && glm::dot(view * k_up, up) > 0) {
        const float elevation = deterministic_math::asin(std::clamp(glm::dot(view * k_forward, up), -1.0f, 1.0f));
        const float limit     = pitch_limit(alignment);
        pitch                 = std::clamp(pitch, std::min(0.0f, -limit - elevation), std::max(0.0f, limit - elevation));
    }
    view = view * deterministic_math::angle_axis(-pitch, glm::vec3{1, 0, 0}) * deterministic_math::angle_axis(turn.z * (1 - alignment), k_forward);
    return glm::normalize(view);
}

auto level_view(glm::quat view, glm::vec3 gravity, float seconds) -> glm::quat {
    const float alignment = gravity_alignment(gravity);
    if (alignment <= 0 || !(seconds > 0))
        return view;
    const auto  up       = up_of(gravity);
    const float fraction = 1 - deterministic_math::exp(-seconds * alignment * k_view_level_rate);
    const auto  forward  = view * k_forward;
    if (const auto across = up - forward * glm::dot(up, forward); glm::length(across) > 1e-3f) {
        const auto  target  = glm::normalize(across);
        const auto  current = view * k_up;
        const float angle   = deterministic_math::atan2(glm::dot(glm::cross(current, target), forward), glm::dot(current, target));
        view                = deterministic_math::angle_axis(angle * fraction, forward) * view;
    }
    const float elevation = deterministic_math::asin(std::clamp(glm::dot(forward, up), -1.0f, 1.0f));
    const float limit     = pitch_limit(alignment);
    if (const auto axis = glm::cross(forward, up); std::abs(elevation) > limit && glm::length(axis) > 1e-6f)
        view = deterministic_math::angle_axis((std::copysign(limit, elevation) - elevation) * fraction, glm::normalize(axis)) * view;
    return glm::normalize(view);
}

auto stance_from_look(glm::quat look, glm::vec3 gravity) -> glm::quat {
    const float alignment = gravity_alignment(gravity);
    if (alignment <= 0)
        return look;
    const auto  up      = up_of(gravity);
    const auto  look_up = look * k_up;
    auto        axis    = glm::cross(look_up, up);
    const float angle   = deterministic_math::atan2(glm::length(axis), glm::dot(look_up, up));
    if (glm::length(axis) < 1e-6f)
        axis = look * k_forward;
    const auto body_up = deterministic_math::angle_axis(angle * alignment, glm::normalize(axis)) * look_up;
    const auto flat    = [&](glm::vec3 value) { return value - body_up * glm::dot(value, body_up); };
    auto       forward = flat(look * k_forward);
    // Looking straight down, the top of the view is ahead; straight up, it is behind.
    if (glm::length(forward) < 1e-2f)
        forward = flat(look_up) * (glm::dot(look * k_forward, body_up) < 0 ? 1.0f : -1.0f);
    return view_toward(forward, body_up);
}
