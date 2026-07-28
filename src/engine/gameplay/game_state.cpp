#include "engine/gameplay/client_state.hpp"
#include "engine/gameplay/game_state.hpp"
#include "engine/graphics/cpu/mesh.hpp"
#include "engine/graphics/graphics_asset_manager.hpp"
#include "engine/graphics/renderer.hpp"
#include "engine/perf/zone_marker.hpp"
#include "engine/ui/dom_node.hpp"
#include "engine/ui/dom_render.hpp"
#include "engine/world/world_chunk_io.hpp"
#include "engine/world/world_chunk_mesh.hpp"

#include <cstddef>
#include <cstdint>

#include <glm/ext/vector_float3.hpp>
#include <glm/ext/vector_float4.hpp>
#include <glm/gtc/quaternion.hpp>

namespace {

constexpr float smoke_gravity{-9.81f};

constexpr float         smoke_cylinder_radius{0.35f};
constexpr float         smoke_cylinder_length{1.0f};
constexpr std::uint32_t smoke_cylinder_circular_subdivision{16};
constexpr std::uint32_t smoke_cylinder_radial_subdivision{1};
constexpr float         smoke_cylinder_mass{1.0f};

constexpr float       smoke_spawn_interval{0.12f};
constexpr float       smoke_spawn_height{6.0f};
constexpr float       smoke_spawn_radius{3.0f};
constexpr std::size_t smoke_max_concurrent{150};

constexpr float smoke_lifespan_min{3.0f};
constexpr float smoke_lifespan_max{50.0f};

// Muted, rough, fully-dielectric green — visually distinct from the cylinder stress test's gray,
// no textures (terrain has no meaningful UVs yet, see world_chunk_mesh.hpp).
constexpr glm::vec4 terrain_base_color{0.45f, 0.55f, 0.35f, 1.0f};
constexpr float     terrain_roughness{0.9f};

// Extracts, uploads, and registers state.world's mesh — called once, right after load_world_chunk
// populates state.world, from both create_new_game and load_game below (the same call site that
// already owns "state.world just changed"). A no-op if the chunk has no surface at all.
auto build_terrain(game_state& state, renderer& engine, render_scene& scene) -> void {
    const cpu_mesh terrain_mesh = extract_surface_nets_mesh(state.world, k_world_chunk_voxel_size);
    if (terrain_mesh.vertices().vertex_count() == 0)
        return;

    graphics_asset_manager assets(engine);
    const handle_mesh_asset           mesh_handle     = assets.upload_mesh(terrain_mesh);
    const handle_primary_pbr_material material_handle = assets.upload_solid_material(terrain_base_color, 0.0f, terrain_roughness);

    rendered_object_primary object;
    object.simple_mesh.mesh             = mesh_handle;
    object.simple_mesh.mesh_state       = render_asset_state::ready;
    object.simple_pbr.material.handle   = material_handle;
    object.simple_pbr.material.state    = render_asset_state::ready;
    const handle_rendered_object_primary render_handle = scene.create_primary(object);

    state.terrain_object                     = state.object_registry.create();
    state.object_registry.get(state.terrain_object)->render_primary = render_handle;
}

} // namespace

auto initialize_game_state(game_state& state, renderer& engine) -> void {
    state.lifespan_dist     = std::uniform_real_distribution<float>{smoke_lifespan_min, smoke_lifespan_max};
    state.spawn_offset_dist = std::uniform_real_distribution<float>{-smoke_spawn_radius, smoke_spawn_radius};

    graphics_asset_manager assets(engine);

    state.cylinder_mesh_handle = assets.upload_mesh(cpu_mesh::make_cylinder(
        smoke_cylinder_radius,
        smoke_cylinder_length,
        smoke_cylinder_circular_subdivision,
        smoke_cylinder_radial_subdivision));

    // Fully dielectric (metallic_factor=0), moderately rough — primary_pbr_material_factors'
    // default metallic_factor is 1.0 (matching glTF's spec default), which would otherwise make
    // this purpose-built stress-test material fully metallic; with a single directional light and
    // no ambient/IBL specular term, that renders pure black everywhere but the direct specular
    // highlight. Explicit factors give it a normal diffuse+ambient response instead.
    state.cylinder_material = assets.upload_solid_material(glm::vec4{1.0f, 1.0f, 1.0f, 1.0f}, 0.0f, 0.6f);

    state.cylinder_shape = make_cylinder_shape(smoke_cylinder_radius, smoke_cylinder_length * 0.5f);
    state.ground_shape   = make_static_plane_shape(glm::vec3{0.0f, 1.0f, 0.0f}, 0.0f);

    state.physics.initialize(glm::vec3{0.0f, smoke_gravity, 0.0f});
    state.physics.create_rigid_body(state.ground_shape.get(), 0.0f, glm::vec3{0.0f}, glm::quat{1.0f, 0.0f, 0.0f, 0.0f});
}

auto gameplay_tick(game_state& state, render_scene& scene, float fixed_dt) -> void {
    perf_zone_cpu zone("gameplay_tick");

    // Must run before anything below mutates local_transform for this tick — see
    // snapshot_previous_transforms's own comment.
    state.object_registry.snapshot_previous_transforms();

    state.physics.step(fixed_dt);

    state.elapsed     += fixed_dt;
    state.spawn_timer += fixed_dt;
    while (state.spawn_timer >= smoke_spawn_interval) {
        state.spawn_timer -= smoke_spawn_interval;
        if (state.spawned.size() >= smoke_max_concurrent)
            continue;

        const glm::vec3 spawn_position{
            state.spawn_offset_dist(state.rng),
            smoke_spawn_height,
            state.spawn_offset_dist(state.rng)};

        rendered_object_primary object;
        object.simple_mesh.mesh                            = state.cylinder_mesh_handle;
        object.simple_mesh.mesh_state                      = render_asset_state::ready;
        object.simple_pbr.material.handle                  = state.cylinder_material;
        object.simple_pbr.material.state                   = render_asset_state::ready;
        const handle_rendered_object_primary render_handle = scene.create_primary(object);

        // Seed local_transform/previous_local_transform with the real spawn pose (create()'s
        // `local` param sets both) rather than leaving them at the default identity — otherwise
        // the very next sync_physics_transforms would move local_transform to the spawn position
        // while previous_local_transform stayed at the origin, and the object would visibly fly
        // in from (0,0,0) on its first rendered frame instead of simply appearing.
        const handle_game_object cylinder_object = state.object_registry.create(transform{.translation = spawn_position});
        game_object*             p_object        = state.object_registry.get(cylinder_object);
        p_object->render_primary                 = render_handle;
        p_object->physics_body                   = state.physics.create_rigid_body(
            state.cylinder_shape.get(),
            smoke_cylinder_mass,
            spawn_position,
            glm::quat{1.0f, 0.0f, 0.0f, 0.0f});

        state.spawned.push_back({.object = cylinder_object, .expire_time = state.elapsed + state.lifespan_dist(state.rng)});
    }

    state.object_registry.sync_physics_transforms(state.physics);
    state.object_registry.tick();

    for (std::size_t i = 0; i < state.spawned.size();) {
        if (state.elapsed >= state.spawned[i].expire_time) {
            state.object_registry.destroy(state.spawned[i].object, scene, state.physics);
            state.spawned[i] = state.spawned.back();
            state.spawned.pop_back();
        } else {
            ++i;
        }
    }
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

    state.object_registry.sync_render_transforms(scene, alpha);

    // UI/DOM content is rebuilt fresh into the per-frame upload ring every frame (never a
    // pool-backed static mesh, since the tree's layout can change every frame) — must happen
    // before render_submit() below, which is why begin_frame_uploads() is a separate call the
    // caller controls the timing of rather than something render_submit() does itself.
    ui_renderer.submit(ui_tree, ui_tree.root(), engine.begin_frame_uploads(), scene);

    // Submit the stress-test scene with fixed directional lighting.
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

auto create_new_game(const std::filesystem::path& save_dir, game_state& state, renderer& engine, render_scene& scene) -> void {
    create_saved_game(save_dir);
    load_world_chunk(save_dir, state.world);
    build_terrain(state, engine, scene);
}

auto load_game(const std::filesystem::path& save_dir, game_state& state, renderer& engine, render_scene& scene) -> void {
    load_world_chunk(save_dir, state.world);
    build_terrain(state, engine, scene);
}
