#include "pch.hpp"
#include "engine/gameplay/game_state.hpp"
#include "engine/gameplay/client_state.hpp"
#include "engine/graphics/cpu/mesh.hpp"
#include "engine/graphics/graphics_asset_manager.hpp"
#include "engine/graphics/renderer.hpp"
#include "engine/perf/zone_marker.hpp"
#include "engine/ui/dom_node.hpp"
#include "engine/ui/dom_render.hpp"
#include "engine/world/terrain_build_tag.hpp"
#include "engine/world/terrain_persistence.hpp"

#include <cstddef>
#include <random>

#include <glm/ext/vector_float4.hpp>

auto initialize_game_state(game_state& state, renderer& engine, const std::filesystem::path& textures_dir) -> void {
    graphics_asset_manager assets(engine);
    const auto              bind = [&state](terrain_material material, handle_primary_pbr_material handle) {
        state.terrain_materials.by_material[static_cast<std::size_t>(material)] = handle;
    };
    // One real photo per non-air material (assets/flat-textures — no dedicated normal maps
    // shipped with them, so upload_photo_material derives one procedurally from each photo's own
    // luminance; see generate_normal_map_from_albedo). None of these categories is a literal
    // "dirt"/"sand"/"ore" photo, so dirt/sand/ore_copper are the closest-looking stand-ins among
    // what's available (bark for dirt, gritty aggregate for sand, oxidized blue-green metal for
    // copper) — trivial to swap for a better match later, this is content, not architecture.
    // metallic/roughness factors are unchanged from the old flat-color placeholders.
    bind(terrain_material::stone, assets.upload_photo_material(textures_dir / "Stone" / "Photoreal_Stone_07-512x512.png", 0.0f, 0.90f));
    bind(terrain_material::dirt, assets.upload_photo_material(textures_dir / "Trees" / "Photoreal_Trees_01-512x512.png", 0.0f, 0.95f));
    bind(terrain_material::sand, assets.upload_photo_material(textures_dir / "Concrete" / "Photoreal_Concrete_04-512x512.png", 0.0f, 0.85f));
    bind(terrain_material::ore_iron, assets.upload_photo_material(textures_dir / "Metal" / "Photoreal_Metal_01-512x512.png", 0.3f, 0.50f));
    bind(terrain_material::ore_copper, assets.upload_photo_material(textures_dir / "Metal" / "Photoreal_Metal_02-512x512.png", 0.3f, 0.50f));

    // This process wants terrain collision now — constructs+initializes physics_world (hard zero
    // gravity, no API — see physics_world.hpp's own class comment) via the lazy accessor rather
    // than a plain member, per the ownership model documented on game_state::request_physics.
    state.request_physics();

    // Small bright sphere for app.cpp's debug collision-test key — visually distinct from every
    // terrain material so it's obvious which object is the test projectile.
    state.debug_projectile_mesh     = assets.upload_mesh(cpu_mesh::make_sphere_octa(0.25f, 2));
    state.debug_projectile_material = assets.upload_solid_material({0.95f, 0.15f, 0.85f, 1.0f}, 0.0f, 0.4f);
}

auto gameplay_tick(game_state& state, float fixed_dt, thread_pool& pool, glm::dvec3 streaming_focus) -> void {
    perf_zone_cpu zone("gameplay_tick");

    // Must run before anything below mutates local_transform for this tick — see
    // snapshot_previous_transforms's own comment.
    state.object_registry.snapshot_previous_transforms();

    // physics_world access is gameplay-tick-rate only (see game_state::request_physics) —
    // pump_ready_colliders installs/replaces detail-chunk colliders prepared off-thread by the
    // same background jobs update_streaming/pump_ready_chunks submit for meshing. Stepping and
    // syncing physics-driven objects (app.cpp's debug collision-test projectiles) must happen
    // before tick(), which is what actually (re)computes object_to_anchor from local_transform.
    if (state.has_physics()) {
        state.request_physics().step(fixed_dt);
        state.object_registry.sync_physics_transforms(state.request_physics());
        state.terrain.pump_ready_colliders(state.request_physics());
    }
    state.object_registry.tick();

    // Renderer-free by construction — see terrain_world::update_streaming's own comment for why
    // that matters for a future headless server.
    state.terrain.update_streaming(streaming_focus, pool);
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

    // Render-rate half of streaming: needs engine/render_scene, so it can't live in
    // update_streaming (gameplay_tick, renderer-free). Focus matches gameplay_tick's own —
    // client.camera.position, not the coarser render_origin.
    state.terrain.pump_ready_chunks(client.camera.position, engine, scene, pool, state.terrain_materials);

    state.object_registry.sync_render_transforms(scene, alpha);

    const VkExtent2D extent = window.extent();

    // UI/DOM content is rebuilt fresh into the per-frame upload ring every frame (never a
    // pool-backed static mesh, since the tree's layout can change every frame) — must happen
    // before render_submit() below, which is why begin_frame_uploads() is a separate call the
    // caller controls the timing of rather than something render_submit() does itself.
    // Unknown occupancy deliberately produces no warning until the canonical leaf chunk is ready;
    // visual LODs are approximations and are never used as a timing-dependent fallback.
    const bool wz_entombed = state.terrain.wz_solid_at(client.camera.position).value_or(false);
    ui_renderer.submit(
        ui_tree,
        ui_tree.root(),
        engine.begin_frame_uploads(),
        scene,
        wz_entombed,
        {static_cast<float>(extent.width), static_cast<float>(extent.height)});

    // Submit the scene with fixed directional lighting.
    const float      aspect = extent.height == 0 ? 1.0f : static_cast<float>(extent.width) / static_cast<float>(extent.height);

    // Camera comes from client (the true, navigated viewpoint), never from state — see
    // camera_policy in game_state.hpp.
    const render_submit_desc submit{
        .p_scene                = &scene,
        .lighting               = {.ambient_radiance            = {0.06f, 0.07f, 0.08f, 1.0f},
                                   .directional_light_direction = {-0.35f, -0.8f, -0.45f, 0.0f},
                                   .directional_light_radiance  = {1.15f, 1.08f, 0.96f, 0.0f}},
        .fog                    = {.color = {0.015f, 0.02f, 0.04f, 1.0f}, .density = 1.0f / 100000.0f, .power = 1.35f, .min_transmittance = 0.15f},
        .render_origin_world    = client.render_origin.position,
        .render_to_clip         = client.camera.render_to_clip(aspect, client.render_origin.position),
        .camera_render_position = client.camera.position_relative_to(client.render_origin.position),
        .camera_near_z          = client.camera.near_z,
        .camera_far_z           = client.camera.far_z,
    };
    engine.render_submit(submit);
}

auto create_new_game(const std::filesystem::path& save_dir, game_state& state) -> void {
    std::random_device random_device;
    const std::uint64_t seed = (static_cast<std::uint64_t>(random_device()) << 32) | static_cast<std::uint64_t>(random_device());

    const std::filesystem::path terrain_dir = save_dir / "terrain";
    // Throws engine_exception on failure — a direct, user-initiated action, so app.cpp's existing
    // menu-action try/catch (or the CLI path's intentional propagate-and-exit) should see it.
    terrain_persistence::save_terrain_world_meta(
        terrain_dir,
        {.build_tag = k_terrain_build_tag, .seed = seed, .layout = state.terrain.layout()});

    state.terrain.reseed(seed, state.terrain.layout());
    state.terrain.bind_save_directory(terrain_dir);
}

auto load_game(const std::filesystem::path& save_dir, game_state& state) -> void {
    const std::filesystem::path terrain_dir = save_dir / "terrain";
    // No backward compatibility: throws (saved_game_version_unsupported) outright on any build-tag
    // mismatch, same as a missing/corrupt file — never migrated, never partially trusted. See
    // docs/main.md's Terrain section and terrain_persistence.hpp's own comment for the policy.
    const terrain_persistence::terrain_world_meta meta = terrain_persistence::load_terrain_world_meta(terrain_dir);

    state.terrain.reseed(meta.seed, meta.layout);
    state.terrain.bind_save_directory(terrain_dir);
}
