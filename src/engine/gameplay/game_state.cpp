#include "engine/gameplay/client_state.hpp"
#include "engine/gameplay/game_state.hpp"
#include "engine/graphics/cpu/mesh.hpp"
#include "engine/graphics/graphics_asset_manager.hpp"
#include "engine/graphics/renderer.hpp"
#include "engine/perf/zone_marker.hpp"
#include "engine/ui/dom_node.hpp"
#include "engine/ui/dom_render.hpp"
#include "engine/world/world_chunk_io.hpp"

#include <cmath>
#include <cstdint>

#include <glm/ext/vector_float3.hpp>
#include <glm/ext/vector_float4.hpp>

namespace {

// Shrinks each debug box slightly relative to its slot's true extent, so adjacent tiles show a
// visible gap instead of looking like one continuous solid surface — the whole point is to see
// the grid's tiling/LOD structure at a glance, see terrain_slot's "TEMPORARILY UNWIRED" comment.
constexpr float k_debug_box_inset{0.85f};

auto terrain_slot_origin(world_chunk_coord coord, world_chunk_lod lod) noexcept -> glm::vec3 {
    return glm::vec3{static_cast<float>(coord.x), 0.0f, static_cast<float>(coord.z)} * world_chunk_lod_extent(lod);
}

// Positions/scales `slot`'s box to its current (coord, lod) bounds and gives it a color-by-LOD
// material. `lod` is fixed for a slot's whole lifetime (see terrain_slot's comment — it's just
// "the Nth tile of level lod"), so the render_primary is only ever created once, the first time a
// slot is used; every later call is just a transform update, no GPU work at all.
auto update_terrain_debug_box(game_state& state, render_scene& scene, terrain_slot& slot, world_chunk_lod lod) -> void {
    game_object* p_object = state.object_registry.get(slot.object);
    if (!p_object) {
        slot.object = state.object_registry.create();
        p_object     = state.object_registry.get(slot.object);
    }

    if (!p_object->render_primary) {
        rendered_object_primary object;
        object.simple_mesh.mesh           = state.terrain_debug_box_mesh;
        object.simple_mesh.mesh_state     = render_asset_state::ready;
        object.simple_pbr.material.handle = state.terrain_debug_box_materials[static_cast<std::size_t>(lod)];
        object.simple_pbr.material.state  = render_asset_state::ready;
        p_object->render_primary          = scene.create_primary(object);
    }

    const float extent = world_chunk_lod_extent(lod);

    // teleport, not continuous: a slot's coord can jump to a totally different tile from one frame
    // to the next (the camera crossing a grid boundary) and should snap straight there —
    // continuous would make sync_render_transforms visibly slide the box in from its previous,
    // unrelated position.
    state.object_registry.set_local_transform(
        slot.object,
        transform{
            .translation = terrain_slot_origin(slot.coord, lod) + glm::vec3{extent * 0.5f},
            .scale       = glm::vec3{extent * k_debug_box_inset},
        },
        transform_change_kind::teleport);
}

// Which grid tile the camera currently stands in, at `lod`'s extent — the terrain grid is always
// reassigned to center on this every frame (see render_tick), so the grid follows the camera
// rather than sitting fixed at the world origin.
auto terrain_grid_center_coord(glm::vec3 camera_position, world_chunk_lod lod) noexcept -> world_chunk_coord {
    const float extent = world_chunk_lod_extent(lod);
    return {
        .x = static_cast<std::int32_t>(std::floor(camera_position.x / extent)),
        .z = static_cast<std::int32_t>(std::floor(camera_position.z / extent)),
    };
}

} // namespace

auto initialize_game_state(game_state& state, renderer& engine) -> void {
    // Uploads the shared debug-box mesh/materials (see game_state.hpp's terrain_debug_box_*
    // comment) — terrain_slots' coordinates themselves are assigned fresh every frame by
    // render_tick, centered on the camera, so there's no per-slot one-time setup needed here.
    graphics_asset_manager assets(engine);
    state.terrain_debug_box_mesh = assets.upload_mesh(cpu_mesh::make_box_frame(1.0f, 0.06f));

    state.terrain_debug_box_materials[static_cast<std::size_t>(world_chunk_lod::lod0)] =
        assets.upload_solid_material({0.2f, 0.9f, 0.2f, 1.0f}, 0.0f, 0.9f);
    state.terrain_debug_box_materials[static_cast<std::size_t>(world_chunk_lod::lod1)] =
        assets.upload_solid_material({0.9f, 0.9f, 0.2f, 1.0f}, 0.0f, 0.9f);
    state.terrain_debug_box_materials[static_cast<std::size_t>(world_chunk_lod::lod2)] =
        assets.upload_solid_material({0.9f, 0.2f, 0.2f, 1.0f}, 0.0f, 0.9f);
}

auto gameplay_tick(game_state& state, float) -> void {
    perf_zone_cpu zone("gameplay_tick");

    // Must run before anything below mutates local_transform for this tick — see
    // snapshot_previous_transforms's own comment. Nothing in this build currently mutates any
    // transform at gameplay-tick rate (the physics/spawner stress test that used to live here was
    // removed) — tick() below still matters, it's what actually (re)computes world_transform for
    // the terrain grid's game_objects, even though none of them ever move.
    state.object_registry.snapshot_previous_transforms();
    state.object_registry.tick();
}

auto render_tick(game_state&         state,
                 const client_state& client,
                 render_scene&       scene,
                 renderer&           engine,
                 rendered_window&    window,
                 float               alpha,
                 const dom_tree&     ui_tree,
                 const dom_render&   ui_renderer) -> void {
    perf_zone_cpu zone("render_tick");

    // All 3 LOD levels render simultaneously, each independently recentered on the camera at its
    // own extent (see k_terrain_grid_radius's comment in game_state.hpp for why they nest rather
    // than tile a shared area) — there's no single "current" level to pick anymore.
    for (std::size_t lod_index = 0; lod_index < k_terrain_lod_count; ++lod_index) {
        const auto             lod    = static_cast<world_chunk_lod>(lod_index);
        const world_chunk_coord center = terrain_grid_center_coord(client.camera.position, lod);

        std::size_t index = 0;
        for (std::int32_t dz = -k_terrain_grid_radius; dz <= k_terrain_grid_radius; ++dz) {
            for (std::int32_t dx = -k_terrain_grid_radius; dx <= k_terrain_grid_radius; ++dx) {
                terrain_slot& slot = state.terrain_slots[lod_index][index++];
                slot.coord          = {.x = center.x + dx, .z = center.z + dz};
                update_terrain_debug_box(state, scene, slot, lod);
            }
        }
    }

    state.object_registry.sync_render_transforms(scene, alpha);

    // UI/DOM content is rebuilt fresh into the per-frame upload ring every frame (never a
    // pool-backed static mesh, since the tree's layout can change every frame) — must happen
    // before render_submit() below, which is why begin_frame_uploads() is a separate call the
    // caller controls the timing of rather than something render_submit() does itself.
    ui_renderer.submit(ui_tree, ui_tree.root(), engine.begin_frame_uploads(), scene);

    // Submit the scene with fixed directional lighting.
    const VkExtent2D extent = window.extent();
    const float      aspect = extent.height == 0 ? 1.0f : static_cast<float>(extent.width) / static_cast<float>(extent.height);

    // Camera comes from client (the true, navigated viewpoint), never from state — see
    // camera_policy in game_state.hpp.
    const render_submit_desc submit{
        .p_scene               = &scene,
        .lighting              = {.ambient_radiance            = {0.06f, 0.07f, 0.08f, 1.0f},
                                  .directional_light_direction = {-0.35f, -0.8f, -0.45f, 0.0f},
                                  .directional_light_radiance  = {1.15f, 1.08f, 0.96f, 0.0f}},
        .world_to_clip         = client.camera.world_to_clip(aspect),
        .camera_world_position = client.camera.position,
    };
    engine.render_submit(submit);
}

auto create_new_game(const std::filesystem::path& save_dir, game_state& state) -> void {
    create_saved_game(save_dir);
    load_world_chunk(save_dir, state.world);
}

auto load_game(const std::filesystem::path& save_dir, game_state& state) -> void {
    load_world_chunk(save_dir, state.world);
}
