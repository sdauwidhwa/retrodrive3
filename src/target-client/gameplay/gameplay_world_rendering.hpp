#pragma once

#include "gameplay/deposit.hpp"
#include "gameplay/game_commands.hpp"
#include "gameplay/gameplay_focus.hpp"
#include "graphics/render_scene.hpp"
#include "graphics/terrain_render_manager.hpp"

#include <map>
#include <span>

struct displayed_deposit {
    deposit  value;
    uint32_t remaining{}; // Units left in a finite deposit.
};
// A finite deposit shrinks as it is emptied.
inline auto deposit_display_radius(const displayed_deposit& shown) -> float {
    if (shown.value.id.kind != deposit_class::finite || !shown.value.amount)
        return shown.value.radius;
    return shown.value.radius * (0.45f + 0.55f * std::cbrt(static_cast<float>(shown.remaining) / static_cast<float>(shown.value.amount)));
}

// What the render thread draws one session's world from, extracted by the main thread for each
// frame. The displayed states are already sampled between snapshots at the render clock.
struct gameplay_world_frame {
    glm::dvec3                                                render_origin_world{0.0};
    glm::mat4                                                 render_to_clip{1.0f};
    glm::vec3                                                 camera_render_position{0.0f};
    float                                                     camera_near_z{0.1f};
    float                                                     camera_far_z{500000.0f};
    std::vector<vessel_state>                                 vessels;
    std::vector<character_walker_state>                       character_walkers;
    std::vector<cargo_crate_state>                            cargo_crates;
    std::vector<displayed_deposit>                            deposits;
    gameplay_focus                                            focus;
    bool                                                      wz_camera_detached{};
    std::optional<structure_part>                             preview;
    bool                                                      wz_preview_valid{};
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
    // A humanoid of rigid pieces: the body, and arms that turn at the shoulders.
    struct character_walker_visual {
        handle_rendered_object_primary                body;
        std::array<handle_rendered_object_primary, 2> arms;
    };
    struct vessel_part_visual {
        handle_rendered_object_primary render;
        glm::mat4                      part_to_vessel{1.0f};
    };
    struct vessel_visual {
        std::vector<vessel_part_visual> parts;
        uint32_t                        layout_revision{};
    };
    std::unordered_map<character_walker_id, character_walker_visual>               character_walker_visuals;
    handle_mesh_asset                                                              character_walker_mesh, character_walker_arm_mesh;
    handle_primary_pbr_material                                                    character_walker_material;
    std::unordered_map<cargo_crate_id, handle_rendered_object_primary>             cargo_crate_visuals;
    handle_mesh_asset                                                              cargo_crate_mesh;
    handle_primary_pbr_material                                                    cargo_crate_material;
    std::unordered_map<vessel_id, vessel_visual>                                   vessel_visuals;
    std::array<handle_mesh_asset, static_cast<size_t>(part_kind::count)>           part_meshes{};
    std::array<handle_primary_pbr_material, static_cast<size_t>(part_kind::count)> part_materials{};
    handle_primary_pbr_material                                                    valid_preview_material, invalid_preview_material;
    // Deposit models by resource and class, loaded from glTF on first use; empty if missing.
    struct deposit_model {
        std::vector<std::pair<handle_mesh_asset, handle_primary_pbr_material>> pieces;
        bool                                                                   wz_loaded{};
    };
    std::filesystem::path                                                                                             deposit_asset_directory;
    std::array<deposit_model, std::to_underlying(deposit_resource::count) * std::to_underlying(deposit_class::count)> deposit_models{};
    std::map<deposit_id, std::vector<handle_rendered_object_primary>>                                                 deposit_visuals;
    handle_rendered_object_primary                                                                                    preview_render;
    graphics::terrain_render_manager                                                                                  terrain_renderer;
};

auto render_gameplay_world(gameplay_world_rendering& rendering, const gameplay_world_frame& frame, graphics::renderer& engine, graphics::render_scene& scene, thread_pool& workers) -> void;
auto close_gameplay_world_rendering(gameplay_world_rendering& rendering, graphics::renderer& engine, graphics::render_scene& scene) -> void;
// The displayed vessel and part of a character's station, if both are shown.
auto displayed_station(std::span<const vessel_state> vessels, const character_walker_state& walker) -> std::optional<std::pair<const vessel_state*, const structure_part*>>;
