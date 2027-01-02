#pragma once

#include "gameplay/deposit.hpp"
#include "gameplay/game_commands.hpp"
#include "gameplay/gameplay_focus.hpp"
#include "graphics/render_scene.hpp"
#include "graphics/terrain_render_manager.hpp"
#include "graphics/tree_render_manager.hpp"

#include <map>
#include <span>

struct displayed_deposit {
    deposit  value;
    uint32_t remaining{}; // Units left in a finite deposit.
};
// A finite deposit shrinks as it is emptied.
inline auto deposit_display_radius(const displayed_deposit& shown) -> float {
    if (shown.value.id.kind != deposit_class::finite || !shown.value.content.count)
        return shown.value.radius;
    return shown.value.radius * (0.45f + 0.55f * std::cbrt(static_cast<float>(shown.remaining) / static_cast<float>(shown.value.content.count)));
}

// What the render thread draws one session's world from, extracted by the main thread for each
// frame. The displayed states are already sampled between snapshots at the render clock.
struct gameplay_world_frame {
    glm::dvec3                                                render_origin_world{0.0};
    glm::mat4                                                 render_to_clip{1.0f};
    double                                                    vessel_render_time{};
    glm::vec3                                                 camera_render_position{0.0f};
    float                                                     camera_near_z{0.1f};
    float                                                     camera_far_z{500000.0f};
    std::vector<vessel_state>                                 vessels;
    std::vector<character_walker_state>                       character_walkers;
    std::vector<displayed_deposit>                            deposits;
    std::vector<faction_monolith>                             faction_monoliths;
    std::shared_ptr<const std::set<tree_id>>                  felled_trees;
    glm::quat                                                 camera_rotation{1, 0, 0, 0}; // +Z ahead, +X left.
    gameplay_focus                                            focus;
    bool                                                      wz_camera_detached{};
    std::optional<structure_part>                             preview;
    std::optional<glm::dvec3>                                 preview_anchor;
    bool                                                      wz_preview_valid{};
    // The preview stands in this vessel's frame, unless anchored in the world; the pipes and cables
    // tool shows its free sockets and the connection laid next.
    vessel_id                                                 build_vessel{};
    std::optional<connection_kind>                            shown_socket_kind;
    std::optional<structure_socket>                           connection_start, aimed_socket;
    std::optional<structure_connection>                       preview_connection;
    // The world locks its own chunk storage. The cover is copied only when its revision changes;
    // without an interest it is empty and terrain is left as it is.
    const terrain_system::world*                              p_terrain_world{};
    std::shared_ptr<const terrain_system::chunk_distance_map> terrain_cover;
    const void*                                               terrain_interest_key{};
    uint64_t                                                  terrain_interest_revision{}, terrain_selection_revision{};
    bool                                                      wz_terrain_lod_coloring{};
    graphics::terrain_render::terrain_mesh_algorithm          terrain_mesh_algorithm{graphics::terrain_render::terrain_mesh_algorithm::smooth};
};

// Render objects of one session's world, owned by the render thread and posed every frame.
struct gameplay_world_rendering {
    // A humanoid of rigid pieces: the body, and arms that turn at the shoulders; what it carries
    // in both hands, and what its main and off hand hold.
    struct character_walker_visual {
        handle_rendered_object_primary                body;
        std::array<handle_rendered_object_primary, 2> arms;
        handle_rendered_object_primary                carried;
        std::array<handle_rendered_object_primary, 2> held;
    };
    // One per part segment, placed as built in its body.
    struct vessel_part_visual {
        handle_rendered_object_primary render;
        glm::mat4                      part_to_body{1.0f};
        uint32_t                       body{};
        structure_part_id              part{};
        part_kind                      kind{};
    };
    // The head and rotor of a part that draws them turning (shaft_propeller_module).
    struct rotor_visual {
        handle_rendered_object_primary head, rotor;
        glm::mat4                      part_to_body{1.0f};
        uint32_t                       body{};
        structure_part_id              part{};
        part_kind                      kind{};
        structure_socket               transmission_root;
        float                          factor{};
        float                          angle{}; // Turned by its displayed speed, on this client alone.
    };
    struct vessel_visual {
        std::vector<rotor_visual>                   rotors;
        std::vector<vessel_part_visual>             parts;
        std::vector<handle_rendered_object_primary> connections;
        std::vector<uint32_t>                       connection_bodies;
        std::vector<handle_mesh_asset>              connection_meshes; // One per connection, built from its curve.
        std::vector<handle_mesh_asset>              part_meshes;       // One per part with parameters.
        uint32_t                                    layout_revision{};
    };
    std::unordered_map<character_walker_id, character_walker_visual>     character_walker_visuals;
    handle_mesh_asset                                                    character_walker_mesh, character_walker_arm_mesh;
    handle_primary_pbr_material                                          character_walker_material;
    std::map<item_kind, handle_mesh_asset>                               held_rod_meshes; // Placeholders by item kind.
    handle_primary_pbr_material                                          held_rod_material;
    std::unordered_map<vessel_id, vessel_visual>                         vessel_visuals;
    std::vector<handle_mesh_asset>                                       part_meshes;          // By part kind; empty for kinds with parameters.
    std::vector<std::vector<handle_mesh_asset>>                          part_fill_meshes;     // By part kind and gameplay container fill step.
    std::vector<std::array<handle_mesh_asset, 2>>                        part_rotor_meshes;    // By part kind: the head and rotor drawn turning.
    double                                                               rotor_time{};         // Of the last frame, in vessel_render_time.
    std::vector<handle_primary_pbr_material>                             part_materials;       // By part kind.
    handle_primary_pbr_material                                          valid_preview_material, invalid_preview_material;
    std::vector<handle_primary_pbr_material>                             connection_materials; // By connection kind.
    handle_mesh_asset                                                    socket_marker_mesh;
    std::vector<handle_rendered_object_primary>                          socket_markers;
    handle_rendered_object_primary                                       preview_connection_render;
    handle_mesh_asset                                                    preview_connection_mesh;
    std::optional<std::tuple<vessel_id, uint32_t, structure_connection>> preview_connection_shown;
    // Deposit models by resource and class, loaded from glTF on first use; empty if missing.
    struct deposit_model {
        std::vector<std::pair<handle_mesh_asset, handle_primary_pbr_material>> pieces;
        bool                                                                   wz_loaded{};
    };
    std::filesystem::path                                               deposit_asset_directory;
    std::map<std::pair<deposit_resource, deposit_class>, deposit_model> deposit_models;
    std::map<deposit_id, std::vector<handle_rendered_object_primary>>   deposit_visuals;
    handle_mesh_asset                                                   monolith_mesh;
    handle_primary_pbr_material                                         monolith_material;
    std::map<faction_id, handle_rendered_object_primary>                monolith_visuals;
    handle_rendered_object_primary                                      preview_render;
    std::array<handle_rendered_object_primary, 2>                       preview_rotor_renders;
    handle_mesh_asset                                                   preview_part_mesh; // For a preview part with parameters.
    std::pair<part_kind, std::vector<float>>                            preview_part_mesh_shape;
    graphics::terrain_render_manager                                    terrain_renderer;
    graphics::tree_render_manager                                       tree_renderer;
};

auto render_gameplay_world(gameplay_world_rendering& rendering, const gameplay_world_frame& frame, graphics::renderer& engine, graphics::render_scene& scene, thread_pool& workers) -> void;
auto close_gameplay_world_rendering(gameplay_world_rendering& rendering, graphics::renderer& engine, graphics::render_scene& scene) -> void;
// The displayed vessel and part of a character's seat, if both are shown.
auto displayed_seat(std::span<const vessel_state> vessels, const character_walker_state& walker) -> std::optional<std::pair<const vessel_state*, const structure_part*>>;
