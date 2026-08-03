#include "engine/gameplay/client_state.hpp"
#include "engine/gameplay/game_state.hpp"
#include "engine/input/input_state.hpp"

#include <algorithm>
#include <cmath>

#include <glm/ext/vector_float3.hpp>
#include <glm/geometric.hpp>

#include <GLFW/glfw3.h>

namespace {

constexpr float k_camera_far_z{500.0f};
constexpr float k_move_speed{8.0f};          // world units/second
constexpr float k_sprint_multiplier{3.0f};
constexpr float k_look_sensitivity{0.0035f}; // radians per pixel of mouse delta
constexpr float k_pitch_limit{1.5533f};      // ~89 degrees — stays just short of vertical, where
                                             // cross(forward, world_up) would degenerate

const glm::vec3 k_world_up{0.0f, 1.0f, 0.0f};

auto forward_from_yaw_pitch(float yaw, float pitch) noexcept -> glm::vec3 {
    return glm::vec3{
        std::cos(pitch) * std::sin(yaw),
        std::sin(pitch),
        std::cos(pitch) * std::cos(yaw),
    };
}

} // namespace

auto initialize_client_state(client_state& client, const game_state& state) -> void {
    // No terrain (or any other spawnable content) to frame anymore — just a reasonable, arbitrary
    // starting viewpoint near the world origin, looking back toward it.
    const glm::dvec3 look_target{0.0, 0.0, 0.0};

    client.camera.position = look_target + glm::dvec3{0.0, 8.0, 25.6};
    client.camera.far_z    = k_camera_far_z;

    const glm::vec3 forward = glm::normalize(glm::vec3{look_target - client.camera.position});
    client.camera_pitch     = std::asin(std::clamp(forward.y, -1.0f, 1.0f));
    client.camera_yaw       = std::atan2(forward.x, forward.z);
    client.camera.target    = client.camera.position + glm::dvec3{forward};
    client.camera.up        = k_world_up;
    client.render_origin.update(client.camera.position);

    client.previous_mouse_position = {};
    (void)state; // not read yet — reserved for e.g. a future spawn-relative starting viewpoint
}

auto update_client_camera(client_state& client, const game_state& state, const input_state& input, float dt) -> void {
    const glm::vec2 mouse_position = input.mouse_position();
    const glm::vec2 mouse_delta    = mouse_position - client.previous_mouse_position;
    client.previous_mouse_position = mouse_position;
    // A fixed/cutscene camera may still be moved by another presentation system, so origin
    // maintenance belongs outside the free-fly input-policy early-out.
    client.render_origin.update(client.camera.position);

    // game_state's policy gate: free navigation is only actually applied when currently allowed.
    // Still tracks previous_mouse_position above even when gated off, so a future frame where
    // free_fly becomes allowed again doesn't see a stale, possibly huge accumulated delta.
    if (state.camera.mode != camera_mode::free_fly)
        return;

    if (input.wz_mouse_button_down(GLFW_MOUSE_BUTTON_RIGHT)) {
        // Subtracting here (not adding) is deliberate: with forward_from_yaw_pitch's convention,
        // increasing yaw actually rotates the view toward its own left (d(forward)/d(yaw) points
        // opposite cross(forward, world_up), this class's own "right") — so dragging the mouse
        // right must *decrease* yaw for the view to turn right, matching everyday drag-to-look
        // expectations.
        client.camera_yaw   -= mouse_delta.x * k_look_sensitivity;
        client.camera_pitch  = std::clamp(client.camera_pitch - mouse_delta.y * k_look_sensitivity, -k_pitch_limit, k_pitch_limit);
    }

    const glm::vec3 forward = forward_from_yaw_pitch(client.camera_yaw, client.camera_pitch);
    const glm::vec3 right   = glm::normalize(glm::cross(forward, k_world_up));

    glm::vec3 move{0.0f};
    if (input.wz_key_down(GLFW_KEY_W))
        move += forward;
    if (input.wz_key_down(GLFW_KEY_S))
        move -= forward;
    if (input.wz_key_down(GLFW_KEY_D))
        move += right;
    if (input.wz_key_down(GLFW_KEY_A))
        move -= right;
    if (input.wz_key_down(GLFW_KEY_SPACE))
        move += k_world_up;
    if (input.wz_key_down(GLFW_KEY_LEFT_CONTROL))
        move -= k_world_up;

    if (glm::length(move) > 0.0f) {
        const float speed       = k_move_speed * (input.wz_key_down(GLFW_KEY_LEFT_SHIFT) ? k_sprint_multiplier : 1.0f);
        client.camera.position += glm::dvec3{glm::normalize(move) * speed * dt};
    }

    client.camera.target = client.camera.position + glm::dvec3{forward};
    client.render_origin.update(client.camera.position);
}
