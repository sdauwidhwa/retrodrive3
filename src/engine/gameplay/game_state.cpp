#include "engine/gameplay/client_state.hpp"
#include "engine/gameplay/game_state.hpp"
#include "engine/graphics/graphics_asset_manager.hpp"
#include "engine/graphics/renderer.hpp"
#include "engine/perf/zone_marker.hpp"
#include "engine/ui/dom_node.hpp"
#include "engine/ui/dom_render.hpp"
#include "engine/world/world_chunk_io.hpp"

#include <cmath>
#include <cstdint>
#include <optional>

#include <glm/ext/vector_float3.hpp>
#include <glm/ext/vector_float4.hpp>

namespace {

auto terrain_slot_origin(world_chunk_coord coord, world_chunk_lod lod) noexcept -> glm::vec3 {
    return glm::vec3{static_cast<float>(coord.x), static_cast<float>(coord.y), static_cast<float>(coord.z)} *
           world_chunk_lod_extent(lod);
}

// Which grid tile the camera currently stands in, at `lod`'s extent — the terrain grid is always
// reassigned to center on this every frame (see render_tick), so the grid follows the camera in
// all 3 axes rather than sitting fixed at the world origin or tiling only a horizontal plane.
auto terrain_grid_center_coord(glm::vec3 camera_position, world_chunk_lod lod) noexcept -> world_chunk_coord {
    const float extent = world_chunk_lod_extent(lod);
    return {
        .x = static_cast<std::int32_t>(std::floor(camera_position.x / extent)),
        .y = static_cast<std::int32_t>(std::floor(camera_position.y / extent)),
        .z = static_cast<std::int32_t>(std::floor(camera_position.z / extent)),
    };
}

// Swaps `slot`'s render_primary for the mesh/material a stream just finished uploading. No
// transform needed: extract_surface_nets_mesh's vertices are already absolute world positions
// (baked in from the source chunk's world_origin), unlike the fixed-size debug boxes this replaced
// — a terrain slot's game_object stays at the identity transform for its whole lifetime.
auto apply_terrain_upload(game_state& state, render_scene& scene, terrain_slot& slot, const world_chunk_stream::completed_upload& upload)
    -> void {
    game_object* p_object = state.object_registry.get(slot.object);
    if (!p_object) {
        slot.object = state.object_registry.create();
        p_object     = state.object_registry.get(slot.object);
    }

    if (p_object->render_primary)
        scene.destroy(p_object->render_primary);

    rendered_object_primary object;
    object.simple_mesh.mesh           = upload.mesh;
    object.simple_mesh.mesh_state     = render_asset_state::ready;
    object.simple_pbr.material.handle = state.terrain_material;
    object.simple_pbr.material.state  = render_asset_state::ready;
    p_object->render_primary          = scene.create_primary(object);
}

// poll() itself is now cheap (see world_chunk_stream's own comment — extraction moved off the main
// thread; poll() only does the GPU upload, measured at under ~1ms). This cap now guards a much
// smaller residual cost, but is kept for the same reason: pool workers finish chunks in bursts
// (e.g. every tile right after a grid recenter), and even a cheap per-slot cost adds up across all
// of k_terrain_grid_tile_count slots if every completed one gets applied the instant it's ready
// rather than spread across a few frames.
constexpr int k_max_terrain_uploads_per_frame{4};

} // namespace

auto initialize_game_state(game_state& state, renderer& engine) -> void {
    // Neutral white + fully dielectric/rough: the real per-material (or per-LOD debug) look comes
    // from world_chunk_mesh.cpp's per-vertex color, which the shader multiplies into base_color —
    // a tinted factor here would double-tint on top of that instead of just scaling
    // roughness/metallic. See game_state.hpp's terrain_material comment for why this is uploaded
    // exactly once here rather than per chunk.
    graphics_asset_manager assets(engine);
    state.terrain_material = assets.upload_solid_material({1.0f, 1.0f, 1.0f, 1.0f}, 0.0f, 0.9f);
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
                 thread_pool&        pool,
                 rendered_window&    window,
                 float               alpha,
                 const dom_tree&     ui_tree,
                 const dom_render&   ui_renderer) -> void {
    perf_zone_cpu zone("render_tick");

    // A debug-color toggle flip needs already-displayed slots recolored, not just whichever slot
    // happens to regenerate next — see world_chunk_stream::recolor's own comment. recolor() itself
    // is cheap now (it only submits a background re-extraction, see its own comment), so unlike
    // poll()'s upload budget below, every slot gets a recolor() call the same frame the toggle
    // flips — recolor()'s own dedup means later frames' calls are free once a slot's result is
    // either in flight or already published, so it's safe to mark this "applied" right away rather
    // than tracking whether every slot was actually reached.
    const bool wz_color_mode_changed = client.wz_debug_color_by_lod != state.terrain_color_by_lod_applied;
    state.terrain_color_by_lod_applied = client.wz_debug_color_by_lod;
    int uploads_this_frame             = 0;

    // All 3 LOD levels render simultaneously, each independently recentered on the camera at its
    // own extent (see k_terrain_grid_radius's comment in game_state.hpp for why they nest rather
    // than tile a shared volume) — there's no single "current" level to pick anymore. Full 3D grid
    // (dx/dy/dz), not just a horizontal plane — see world_chunk_coord's own comment.
    for (std::size_t lod_index = 0; lod_index < k_terrain_lod_count; ++lod_index) {
        const auto             lod    = static_cast<world_chunk_lod>(lod_index);
        const world_chunk_coord center = terrain_grid_center_coord(client.camera.position, lod);

        std::size_t index = 0;
        for (std::int32_t dz = -k_terrain_grid_radius; dz <= k_terrain_grid_radius; ++dz) {
            for (std::int32_t dy = -k_terrain_grid_radius; dy <= k_terrain_grid_radius; ++dy) {
                for (std::int32_t dx = -k_terrain_grid_radius; dx <= k_terrain_grid_radius; ++dx) {
                    terrain_slot& slot = state.terrain_slots[lod_index][index++];
                    slot.coord          = {.x = center.x + dx, .y = center.y + dy, .z = center.z + dz};
                    // Always requested, regardless of this frame's upload budget — request() itself
                    // is cheap (a no-op once a slot already targets this coord/lod) and generation
                    // needs to be kept moving on the pool even while the main thread is throttling
                    // how fast it *consumes* finished results.
                    slot.stream.request(pool, lod, terrain_slot_origin(slot.coord, lod), client.wz_debug_color_by_lod);

                    if (wz_color_mode_changed)
                        slot.stream.recolor(pool, client.wz_debug_color_by_lod);

                    if (uploads_this_frame >= k_max_terrain_uploads_per_frame)
                        continue; // budget spent — this slot's poll() waits for a later frame

                    if (std::optional<world_chunk_stream::completed_upload> upload = slot.stream.poll(engine)) {
                        apply_terrain_upload(state, scene, slot, *upload);
                        ++uploads_this_frame;
                    }
                }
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
