#pragma once

#include "core/large_world.hpp"
#include "gameplay/game_commands.hpp"
#include "graphics/camera_info.hpp"
#include "graphics/terrain_render_manager.hpp"
#include "scene/client_game_object.hpp"

#include <glm/ext/vector_float2.hpp>

struct game_state;
class input_state;
class rendered_window;
class dom_tree;
class dom_render;
class ui_canvas;
namespace net {
class client_session;
}

// The client-local counterpart to game_state's camera_policy (see game_state.hpp): where
// game_state says what camera behavior is currently *allowed*, client_state holds the actual,
// live-navigated camera — the "true" viewpoint. Never simulated, never part of game_state, the
// same way docs/main.md's "## Multiplayer" section requires of any other client-local
// presentation data. One per local client; not meaningful in the main menu (no 3D scene to view).
struct client_state {
    player_id                   player{}; // assigned by the server
    client_game_object_registry object_registry;
    camera_info                 camera;
    // Presentation-local only. Physics owns a distinct simulation origin: a headless server has
    // no camera, and two distant clients cannot drive one shared Jolt origin.
    floating_origin             render_origin;

    // The request handle refers to game-owned loading data. Mesh jobs, GPU staging, and the
    // visible cover belong exclusively to this client and never feed back into game state.
    terrain_system::interest_id terrain_interest{};
    terrain_render_manager      terrain_renderer;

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
    float                                                  spectator_move_speed{8.0f};
    bool                                                   piloting{};
    bool                                                   ship_clock_started{};
    double                                                 ship_render_time{};
    std::vector<ship_state>                                displayed_ships;
    std::unordered_map<ship_id, handle_client_game_object> ship_objects;
    handle_mesh_asset                                      ship_mesh;
    handle_primary_pbr_material                            ship_material;
};

// Places the camera at a neutral default viewpoint and initializes its navigation basis.
auto initialize_client_state(client_state& client, game_state& state, player_id player) -> void;

// Publishes the viewpoint as an explicit game-owned request, independently of fixed ticks.
auto update_client_terrain_interest(client_state& client, game_state& state) -> void;
auto release_client_terrain_interest(client_state& client, game_state& state) -> void;

// Display-free regression checks for request ownership, client isolation, and tick independence.
auto run_client_state_self_check(std::uint64_t seed) -> void;
auto run_ship_presentation_self_check() -> void;

// Called once per *rendered* frame (not per fixed gameplay tick — this is presentation-local, not
// simulated), before render_tick. Mouse history and the presentation render origin are maintained
// in every camera mode; spectator input is applied only when state.camera.mode == camera_mode::
// spectator. Right-mouse-button-held + mouse delta adjusts look direction; WASD/Space/Left Ctrl
// move; Left Shift sprints; mouse wheel adjusts move speed.
auto update_client_camera(client_state& client, const game_state& state, const input_state& input, float dt) -> void;

auto render_tick(const game_state& state,
                 client_state&     client,
                 render_scene&     scene,
                 renderer&         engine,
                 rendered_window&  window,
                 thread_pool&      workers,
                 float             alpha,
                 const dom_tree&   ui_tree,
                 const dom_render& ui_renderer,
                 const ui_canvas*  p_canvas = nullptr) -> void;

auto client_fixed_tick(client_state& client, const game_state& state) -> void;
auto update_client_ship_controls(client_state& client, const game_state& state, net::client_session& session, const input_state& input, float dt, bool blocked) -> void;
auto close_client_ships(client_state& client, renderer& engine, render_scene& scene) -> void;
