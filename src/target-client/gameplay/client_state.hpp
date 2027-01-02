#pragma once

#include "core/large_world.hpp"
#include "gameplay/game_commands.hpp"
#include "gameplay/game_content.hpp"
#include "gameplay/gameplay_focus.hpp"
#include "gameplay/gameplay_world_rendering.hpp"
#include "graphics/camera_info.hpp"
#include "utils/debug_table.hpp"

#include <glm/ext/vector_float2.hpp>
#include <set>
#include <variant>

struct game_state;
namespace input {
class controls;
}
namespace net {
class client_session;
}

// A part is placed; a connection kind is laid between two of its free sockets.
using build_palette_entry = std::variant<part_kind, connection_kind>;

// Each client chooses its own focus from the control modes allowed by the server.
struct client_state {
    player_id                     player{};  // assigned by the server
    faction_id                    faction{}; // The player's, from factions.
    faction_roster                factions;  // Copied from the replica every frame.
    std::vector<faction_monolith> faction_monoliths;
    graphics::camera_info         camera;
    // Presentation-local only. Physics owns a distinct simulation origin: a headless server has
    // no camera, and two distant clients cannot drive one shared Jolt origin.
    floating_origin               render_origin;

    // The request handle refers to game-owned loading data. The render thread meshes a copy of the
    // cover, taken when its revision changes, and never feeds back into game state.
    terrain_system::interest_id                               terrain_interest{};
    std::shared_ptr<const terrain_system::chunk_distance_map> terrain_cover;
    uint64_t                                                  terrain_cover_revision{};
    bool                                                      wz_terrain_lod_coloring{};
    graphics::terrain_render::terrain_mesh_algorithm          terrain_mesh_algorithm{graphics::terrain_render::terrain_mesh_algorithm::smooth};

    // The camera's orientation, kept rather than re-derived from camera.target, which loses roll.
    glm::quat camera_view{1, 0, 0, 0};

    // Started by the start sprint action, ended when movement input drops below a threshold.
    bool wz_sprint_latched{};

    // The camera looks through the focused character's eyes. Detached at a helm, it orbits the
    // helm's vessel (vessel awareness). Detached elsewhere outside vessels, it flies freely and only
    // follows once the character gets farther than the follow limit, keeping its offset from then
    // on (battlefield awareness, and colony management near the faction's buildings). Every
    // character has these awareness skills until skills exist. The orbit's yaw and pitch are in
    // orbit_frame, whose up gravity turns toward its own and free space leaves alone.
    gameplay_focus            camera_focus;
    bool                      wz_camera_detached{};
    vessel_id                 camera_orbit_vessel{}; // While detached at a helm.
    float                     orbit_yaw{}, orbit_pitch{};
    glm::quat                 orbit_frame{1, 0, 0, 0};
    double                    orbit_distance{}; // Zero until the orbit is placed around a new asset.
    std::optional<glm::dvec3> follow_anchor;    // The followed asset's position last frame.

    // Wheel-adjustable spectator navigation speed in world units per second.
    float                                        spectator_move_speed{8.0f};
    gameplay_focus                               focus;
    std::set<gameplay_asset>                     marked_assets; // Shown with a marker on this client only.
    // While a creation is pending: the highest ID known when it was requested.
    std::optional<vessel_id>                     build_on_spawn;
    std::optional<character_walker_id>           walk_on_spawn;
    character_walker_id                          last_controlled_character{};
    // Look relative to the displayed walker's reference frame, which trails the newest snapshot. When
    // the displayed frame changes, the look is re-expressed in it, keeping the view where it was.
    glm::quat                                    walker_look{1, 0, 0, 0};
    glm::quat                                    walker_reference{1, 0, 0, 0}; // The displayed frame of the last update.
    uint32_t                                     walker_reference_epoch{};     // Of the displayed walker.
    character_walker_id                          walker_look_character{};
    bool                                         vessel_clock_started{};
    double                                       vessel_render_time{};
    std::vector<vessel_state>                    displayed_vessels;
    std::vector<character_walker_state>          displayed_character_walkers;
    // Deposits are found from the seed near the camera, a few cells per frame.
    std::map<deposit_id, std::optional<deposit>> deposit_cache;
    std::vector<deposit_id>                      deposit_scan;
    std::optional<glm::dvec3>                    deposit_scan_center;
    std::vector<displayed_deposit>               displayed_deposits;
    std::optional<structure_part>                preview;
    std::optional<glm::dvec3>                    preview_anchor; // While placing a first part: where it goes in the world, turned by its own rotation.
    bool                                         preview_valid{};
    build_palette_entry                          build_choice{find_record<structure_part_definition>(engine_records::main_engine).value_or(part_kind{})};
    glm::quat                                    build_rotation{1, 0, 0, 0};
    std::map<part_kind, std::vector<float>>      build_parameters;    // Set in the Build window; minimums until then.
    std::set<part_kind>                          build_rigid;         // Hinged part kinds to build rigid.
    bool                                         wz_build_centered{}; // As while build.center is held.
    bool                                         wz_build_fit{};      // A click picks the free end a corridor is fitted from, as build.fit does.
    std::string                                  build_status;
    // B builds: the character from its eyes, or from the free camera near the faction's buildings;
    // the debug free camera anywhere.
    bool                                         wz_building{};
    // The vessel aimed at, or the one a connection or corridor started on.
    vessel_id                                    build_vessel{};
    // A connection starts at a clicked socket and is laid when a second one is clicked.
    std::optional<structure_socket>              connection_start, aimed_socket;
    std::optional<structure_connection>          preview_connection;
    // A corridor is fitted from a chosen free end to the one aimed at.
    std::optional<structure_mount>               fit_start;
    vessel_id                                    fit_vessel{};
    std::string                                  build_hint;
    // An interaction picked by scrolling: the row within its object, while the aim stays on the
    // object aimed at then (key, empty for none).
    struct interaction_pick {
        std::string key;
        size_t      row{};
        std::string aimed;
    };
    std::optional<interaction_pick> interaction_picked;
};

// Places the camera at a neutral default viewpoint and initializes its navigation basis.
auto initialize_client_state(client_state& client, game_state& state, player_id player) -> void;

// Publishes the viewpoint as an explicit game-owned request, independently of fixed ticks.
auto update_client_terrain_interest(client_state& client, game_state& state) -> void;
auto release_client_terrain_interest(client_state& client, game_state& state) -> void;

auto select_gameplay_focus(client_state& client, const game_state& state, gameplay_focus choice) -> bool;
// Detached from the character's eyes: orbiting its helm's vessel or flying freely.
auto wz_camera_detached(const client_state& client) -> bool;
// Whether B builds from the current view.
auto wz_can_build(const client_state& client) -> bool;
enum class character_awareness_skill {
    vessel,      // At a helm, the camera orbits its vessel.
    battlefield, // Outside vessels and away from the faction's buildings, the camera flies freely.
    colony,      // Near the faction's buildings, the camera flies freely and builds.
};
// Every character has every awareness skill until skills exist.
auto wz_has_awareness(const character_walker_state& walker, character_awareness_skill skill) -> bool;

// Copies what the render thread needs for this frame; the terrain cover only when it changed.
auto extract_gameplay_world_frame(client_state& client, const game_state& state, glm::vec2 viewport) -> gameplay_world_frame;

auto update_client_gameplay(client_state& client, const game_state& state, net::client_session& session, const input::controls& input, float dt) -> void;

auto submit_first_part(client_state& client, net::client_session& session, const vessel_snapshot& latest, glm::dvec3 position, glm::quat rotation, const structure_part& part) -> void;
auto request_character_walker_creation(client_state& client, net::client_session& session, const vessel_snapshot& latest) -> void;
auto update_client_deposits(client_state& client, const game_state& state) -> void;
// Nothing for an interaction that is not available now; a container opens its storage.
using interaction_action = std::variant<std::monostate, game_command, container_ref>;
struct interaction_option {
    std::string                 object;     // Shown on the object's first row.
    std::string                 label;
    std::string                 key;        // Names the object from frame to frame.
    double                      distance{}; // From the character; orders the objects.
    std::optional<double>       aim;        // Along the view ray to where it is hit.
    interaction_action          action;
    std::optional<game_command> first;      // Sent before the action, such as taking the tool it needs in hand.
};
// What the focused character can do around it (docs/key_bindings.md#interaction-panel), each object's
// rows together, nearest object first.
auto interaction_options(const client_state& client, const game_state& state) -> std::vector<interaction_option>;
// The selected row: the one picked by scrolling while the aim stays where it was, else the aimed
// object's first, else the first. Scrolling up (positive) or down picks the row above or below.
auto select_interaction(client_state& client, const std::vector<interaction_option>& options, float scroll) -> std::optional<size_t>;
// Dropping what the character carries in both hands, thrown at the speed; none while it carries nothing.
auto drop_carried(const character_walker_state& walker, float speed) -> std::optional<drop_item_command>;
struct world_marker {
    std::string name;
    glm::dvec3  position{};
    bool        wz_asset{}; // Marked by the player; others follow from the tool in hand.
};
// The marked assets, and the deposits the tool in the focused character's main hand works on.
auto                   world_markers(const client_state& client) -> std::vector<world_marker>;
inline constexpr float k_marker_edge = 24; // Pixels from the viewport's edge a marker out of view is held at.
struct projected_marker {
    glm::vec2 point{};
    bool      wz_in_view{}; // Else the point lies on the edge, toward the position.
};
auto project_marker(const client_state& client, glm::vec2 viewport, glm::dvec3 position) -> projected_marker;
auto describe_nearby_deposits(const client_state& client) -> std::vector<debug_table_row>;
// The displayed vessel and part of a character's seat, if both are shown.
auto displayed_seat(const client_state& client, const character_walker_state& walker) -> std::optional<std::pair<const vessel_state*, const structure_part*>>;
auto update_vessel_builder(client_state& client, net::client_session& session, const input::controls& input, glm::vec2 viewport, float dt) -> void;
auto chosen_part_parameters(const client_state& client, part_kind kind) -> std::vector<float>;
// The unit view ray through a viewport point, in world axes from the camera; none outside the viewport.
auto cursor_ray(const client_state& client, glm::vec2 viewport, glm::vec2 point) -> std::optional<glm::vec3>;
struct hovered_vessel_part {
    vessel_id         vessel{};
    structure_part_id part{};
    auto              operator==(const hovered_vessel_part&) const -> bool = default;
};
struct hovered_character_walker {
    character_walker_id character{};
    auto                operator==(const hovered_character_walker&) const -> bool = default;
};
struct hovered_faction_monolith {
    faction_id faction{};
    auto       operator==(const hovered_faction_monolith&) const -> bool = default;
};
using hovered_world_object = std::variant<hovered_vessel_part, hovered_character_walker, hovered_faction_monolith>;
// The nearest displayed part or character on the view ray through a viewport point.
auto hovered_world_object_at(const client_state& client, glm::vec2 viewport, glm::vec2 point) -> std::optional<hovered_world_object>;
auto vessel_status_text(command_status status) -> std::string_view;
