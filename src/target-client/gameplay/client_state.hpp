#pragma once

#include "core/large_world.hpp"
#include "gameplay/game_commands.hpp"
#include "gameplay/gameplay_focus.hpp"
#include "graphics/camera_info.hpp"
#include "graphics/terrain_render_manager.hpp"
#include "scene/client_game_object.hpp"

#include <glm/ext/vector_float2.hpp>

struct game_state;
class input_state;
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

    // input_state only exposes absolute mouse position, not a per-frame delta — this is last
    // frame's position for spectator drag-to-look.
    glm::vec2 previous_mouse_position{0.0f};

    // Wheel-adjustable spectator navigation speed in world units per second.
    float                                                              spectator_move_speed{8.0f};
    gameplay_focus                                                     focus;
    bool                                                               build_on_spawn{}, walk_on_spawn{};
    vessel_id                                                          last_controlled_vessel{};
    character_walker_id                                                last_controlled_character{};
    // Look relative to the walker's reference frame; resynced when the server changes the frame.
    float                                                              walker_yaw{}, walker_pitch{};
    uint32_t                                                           walker_reference_epoch{};
    character_walker_id                                                walker_look_character{};
    double                                                             rts_distance{60.0};
    bool                                                               vessel_clock_started{};
    double                                                             vessel_render_time{};
    std::vector<vessel_state>                                          displayed_vessels;
    std::vector<character_walker_state>                                displayed_character_walkers;
    std::unordered_map<character_walker_id, handle_client_game_object> character_walker_objects;
    handle_mesh_asset                                                  character_walker_mesh;
    handle_primary_pbr_material                                        character_walker_material;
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
auto update_client_gameplay(client_state& client, const game_state& state, net::client_session& session, const input_state& input, float dt, bool blocked) -> void;
auto close_client_vessels(client_state& client, graphics::renderer& engine, graphics::render_scene& scene) -> void;

auto request_vessel_creation(client_state& client, net::client_session& session) -> void;
auto request_character_walker_creation(client_state& client, net::client_session& session) -> void;
auto update_vessel_builder(client_state& client, net::client_session& session, const input_state& input, glm::vec2 viewport, float dt, bool blocked) -> void;
auto vessel_status_text(command_status status) -> std::string_view;
auto sync_vessel_visuals(client_state& client, graphics::renderer& engine, graphics::render_scene& scene) -> void;
