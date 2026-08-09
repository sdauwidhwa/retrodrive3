#pragma once

#include "engine/core/large_world.hpp"
#include "engine/graphics/camera_info.hpp"

#include <glm/ext/vector_float2.hpp>

// Forward-declared rather than included in full — same discipline as game_state.hpp: this header
// only needs reference parameters, never a complete type as a member. client_state.cpp, which
// actually reads their fields/methods, includes the real headers.
struct game_state;
class input_state;

// The client-local counterpart to game_state's camera_policy (see game_state.hpp): where
// game_state says what camera behavior is currently *allowed*, client_state holds the actual,
// live-navigated camera — the "true" viewpoint. Never simulated, never part of game_state, the
// same way docs/main.md's "## Multiplayer" section requires of any other client-local
// presentation data. One per local client; not meaningful in the main menu (no 3D scene to view).
struct client_state {
    camera_info     camera;
    // Presentation-local only. Physics owns a distinct simulation origin: a headless server has
    // no camera, and two distant clients cannot drive one shared Bullet origin.
    floating_origin render_origin;

    // Spectator navigation basis, kept here rather than re-derived from camera.target every frame
    // (which would need an atan2/asin round-trip and can't disambiguate roll) — yaw/pitch are the
    // authoritative orientation, camera.target is recomputed from them each update.
    float camera_yaw{0.0f};
    float camera_pitch{0.0f};

    // input_state only exposes absolute mouse position, not a per-frame delta — this is last
    // frame's position so update_client_camera can compute one itself.
    glm::vec2 previous_mouse_position{0.0f};

    // Spectator move speed, in world units/second — mouse-wheel adjustable (see
    // update_client_camera) so flying across a scale that spans meters to kilometers doesn't force
    // a single fixed speed to be either painfully slow or uncontrollably fast.
    float spectator_move_speed{8.0f};
};

// Places the camera at a reasonable default starting viewpoint, and back-derives
// camera_yaw/camera_pitch from that initial look direction so the first frame of navigation input
// blends in smoothly instead of snapping. Call once, right after a game_state is constructed and
// populated (mirrors initialize_game_state's role for game_state itself).
auto initialize_client_state(client_state& client, const game_state& state) -> void;

// Called once per *rendered* frame (not per fixed gameplay tick — this is presentation-local, not
// simulated), before render_tick. Mouse history and the presentation render origin are maintained
// in every camera mode; spectator input is applied only when state.camera.mode == camera_mode::
// spectator. Right-mouse-button-held + mouse delta adjusts look direction; WASD/Space/Left Ctrl
// move; Left Shift sprints; mouse wheel adjusts move speed.
auto update_client_camera(client_state& client, const game_state& state, const input_state& input, float dt) -> void;
