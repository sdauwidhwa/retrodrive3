#pragma once

#include "core/large_world.hpp"
#include "gameplay/game_commands.hpp"
#include "gameplay/gameplay_focus.hpp"
#include "graphics/camera_info.hpp"
#include "graphics/terrain_render_manager.hpp"
#include "scene/client_game_object.hpp"

#include <glm/ext/vector_float2.hpp>

struct game_state;
namespace input {
class controls;
}
namespace graphics {
class rendered_window;
}
class dom_tree;
class dom_render;
class ui_canvas;
namespace net {
class client_session;
}

// Each client chooses its own focus from the control modes allowed by the server.
struct client_state {
    player_id                   player{}; // assigned by the server
    client_game_object_registry object_registry;
    graphics::camera_info       camera;
    // Presentation-local only. Physics owns a distinct simulation origin: a headless server has
    // no camera, and two distant clients cannot drive one shared Jolt origin.
    floating_origin             render_origin;

    // The request handle refers to game-owned loading data. Mesh jobs, GPU staging, and the
    // visible cover belong exclusively to this client and never feed back into game state.
    terrain_system::interest_id      terrain_interest{};
    graphics::terrain_render_manager terrain_renderer;

    // Spectator navigation basis, kept here rather than re-derived from camera.target every frame
    // (which would need an atan2/asin round-trip and can't disambiguate roll) — yaw/pitch are the
    // authoritative orientation, camera.target is recomputed from them each update.
    float camera_yaw{0.0f};
    float camera_pitch{0.0f};

    // Started by the start sprint action, ended when movement input drops below a threshold.
    bool wz_sprint_latched{};

    // The camera follows the focused vessel or character. Attached, it orbits a vessel (world-axis
    // offset) or looks through the character's eyes. Detached, it flies freely and only follows
    // once the asset gets farther than the follow limit, keeping its offset from then on.
    gameplay_focus            camera_focus;
    bool                      wz_camera_detached{};
    float                     orbit_yaw{}, orbit_pitch{};
    double                    orbit_distance{}; // Zero until the orbit is placed around a new asset.
    std::optional<glm::dvec3> follow_anchor;    // The followed asset's position last frame.

    // Wheel-adjustable spectator navigation speed in world units per second.
    float                               spectator_move_speed{8.0f};
    gameplay_focus                      focus;
    // While a creation is pending: the highest ID known when it was requested.
    std::optional<vessel_id>            build_on_spawn;
    std::optional<character_walker_id>  walk_on_spawn;
    vessel_id                           last_controlled_vessel{};
    character_walker_id                 last_controlled_character{};
    // Look relative to the walker's reference frame; resynced when the server changes the frame.
    float                               walker_yaw{}, walker_pitch{};
    uint32_t                            walker_reference_epoch{};
    character_walker_id                 walker_look_character{};
    bool                                vessel_clock_started{};
    double                              vessel_render_time{};
    std::vector<vessel_state>           displayed_vessels;
    std::vector<character_walker_state> displayed_character_walkers;
    // A humanoid of rigid pieces: the body, and arms that turn at the shoulders.
    struct character_walker_visual {
        handle_client_game_object                root;
        std::array<handle_client_game_object, 2> arms;
    };
    std::unordered_map<character_walker_id, character_walker_visual> character_walker_objects;
    handle_mesh_asset                                                character_walker_mesh, character_walker_arm_mesh;
    handle_primary_pbr_material                                      character_walker_material;
    std::vector<cargo_crate_state>                                   displayed_cargo_crates;
    std::unordered_map<cargo_crate_id, handle_client_game_object>    cargo_crate_objects;
    handle_mesh_asset                                                cargo_crate_mesh;
    handle_primary_pbr_material                                      cargo_crate_material;
    struct vessel_visual {
        handle_client_game_object root;
        uint32_t                  revision{};
    };
    std::unordered_map<vessel_id, vessel_visual>                                   vessel_objects;
    std::array<handle_mesh_asset, static_cast<size_t>(part_kind::count)>           part_meshes{};
    std::array<handle_primary_pbr_material, static_cast<size_t>(part_kind::count)> part_materials{};
    handle_primary_pbr_material                                                    valid_preview_material, invalid_preview_material;
    handle_client_game_object                                                      preview_object;
    std::optional<structure_part>                                                  preview;
    bool                                                                           preview_valid{};
    part_kind                                                                      build_part{part_kind::main_engine};
    glm::quat                                                                      build_rotation{1, 0, 0, 0};
    std::string                                                                    build_status;
};

// Places the camera at a neutral default viewpoint and initializes its navigation basis.
auto initialize_client_state(client_state& client, game_state& state, player_id player) -> void;

// Publishes the viewpoint as an explicit game-owned request, independently of fixed ticks.
auto update_client_terrain_interest(client_state& client, game_state& state) -> void;
auto release_client_terrain_interest(client_state& client, game_state& state) -> void;

auto select_gameplay_focus(client_state& client, const game_state& state, gameplay_focus choice) -> bool;

auto render_tick(const game_state&          state,
                 client_state&              client,
                 graphics::render_scene&    scene,
                 graphics::renderer&        engine,
                 graphics::rendered_window& window,
                 thread_pool&               workers,
                 float                      alpha,
                 const dom_tree&            ui_tree,
                 const dom_render&          ui_renderer,
                 const ui_canvas*           p_canvas  = nullptr,
                 const dom_tree*            p_overlay = nullptr) -> void;

auto client_fixed_tick(client_state& client, const game_state& state) -> void;
auto update_client_gameplay(client_state& client, const game_state& state, net::client_session& session, const input::controls& input, float dt) -> void;
auto close_client_vessels(client_state& client, graphics::renderer& engine, graphics::render_scene& scene) -> void;

auto request_vessel_creation(client_state& client, net::client_session& session, const vessel_snapshot& latest) -> void;
auto request_character_walker_creation(client_state& client, net::client_session& session, const vessel_snapshot& latest) -> void;
// Unlike the others, crate creation keeps the current view: crates are made where you stand.
auto request_cargo_crate_creation(client_state& client, net::client_session& session) -> void;
auto request_cargo_crate_removal(client_state& client, net::client_session& session, const vessel_snapshot& latest) -> void;
auto request_sample_items(client_state& client, net::client_session& session, const vessel_snapshot& latest) -> void;
// The nearest crate on the view ray within the character's reach, or zero.
auto aimed_cargo_crate(const client_state& client, const vessel_snapshot& latest) -> cargo_crate_id;
// The station handle the focused character looks at within reach, by vessel and part.
auto aimed_station(const client_state& client) -> std::optional<std::pair<vessel_id, structure_part_id>>;
// The displayed vessel and part of a character's station, if both are shown.
auto displayed_station(const client_state& client, const character_walker_state& walker) -> std::optional<std::pair<const vessel_state*, const structure_part*>>;
auto update_vessel_builder(client_state& client, net::client_session& session, const input::controls& input, glm::vec2 viewport, float dt) -> void;
auto vessel_status_text(command_status status) -> std::string_view;
auto sync_vessel_visuals(client_state& client, graphics::renderer& engine, graphics::render_scene& scene) -> void;
