#pragma once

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
    camera_info camera;

    // Free-fly navigation basis, kept here rather than re-derived from camera.target every frame
    // (which would need an atan2/asin round-trip and can't disambiguate roll) — yaw/pitch are the
    // authoritative orientation, camera.target is recomputed from them each update.
    float camera_yaw{0.0f};
    float camera_pitch{0.0f};

    // input_state only exposes absolute mouse position, not a per-frame delta — this is last
    // frame's position so update_client_camera can compute one itself.
    glm::vec2 previous_mouse_position{0.0f};

    // Debug visualization: tint terrain by which LOD it's currently showing instead of its real
    // material color (see world_chunk_mesh.hpp's color_by_lod). Purely a client-local presentation
    // preference — same reasoning as camera itself, this has no business living in game_state.
    // Toggled by update_client_camera on an L keypress.
    bool wz_debug_color_by_lod{false};
};

// Places the camera outside the day-1 world chunk looking at its center, and back-derives
// camera_yaw/camera_pitch from that initial look direction so the first frame of navigation input
// blends in smoothly instead of snapping. Call once, right after a game_state is constructed and
// populated (mirrors initialize_game_state's role for game_state itself).
auto initialize_client_state(client_state& client, const game_state& state) -> void;

// Called once per *rendered* frame (not per fixed gameplay tick — this is presentation-local, not
// simulated), before render_tick. No-ops entirely unless state.camera.mode == camera_mode::
// free_fly — that check is game_state's policy actually taking effect, not just documentation.
// Right-mouse-button-held + mouse delta adjusts look direction; WASD/Space/Left Ctrl move; Left
// Shift sprints.
auto update_client_camera(client_state& client, const game_state& state, const input_state& input, float dt) -> void;
