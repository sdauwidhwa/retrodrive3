#include "engine/gameplay/game_state.hpp"
#include "engine/graphics/cpu/mesh.hpp"
#include "engine/graphics/renderer.hpp"
#include "engine/perf/zone_marker.hpp"
#include "engine/ui/dom_node.hpp"
#include "engine/ui/dom_render.hpp"
#include "engine/world/world_chunk_io.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include <glm/ext/vector_float3.hpp>
#include <glm/gtc/quaternion.hpp>

namespace {

constexpr float smoke_camera_fov_y{1.0471975512f};
constexpr float smoke_camera_near_z{0.1f};
constexpr float smoke_camera_far_z{100.0f};
constexpr float smoke_camera_height{6.0f};
constexpr float smoke_camera_distance{10.0f};
constexpr float smoke_camera_target_height{0.5f};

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

// cpu_mesh stays pipeline-agnostic (generic channels only) — this is the stress-test-specific
// glue that interleaves it into the concrete vertex layout pipeline_primary's gbuffer pass reads.
auto to_primary_vertices(const cpu_mesh& mesh) -> std::vector<primary_meshing_simple_vertex> {
    const auto positions = mesh.vertices().positions();
    const auto normals   = mesh.vertices().normals();
    const auto texcoords = mesh.vertices().texcoords0();
    const auto tangents  = mesh.vertices().tangents();

    std::vector<primary_meshing_simple_vertex> result(mesh.vertices().vertex_count());
    for (std::size_t i = 0; i < result.size(); ++i) {
        result[i] = primary_meshing_simple_vertex{
            .position = positions[i],
            .normal   = normals[i],
            .tangent  = tangents[i],
            .texcoord = texcoords[i],
            .color    = glm::vec4{1.0f, 1.0f, 1.0f, 1.0f},
        };
    }
    return result;
}

} // namespace

auto initialize_game_state(game_state& state, renderer& engine) -> void {
    state.lifespan_dist     = std::uniform_real_distribution<float>{smoke_lifespan_min, smoke_lifespan_max};
    state.spawn_offset_dist = std::uniform_real_distribution<float>{-smoke_spawn_radius, smoke_spawn_radius};

    state.camera.position = glm::vec3{0.0f, smoke_camera_height, smoke_camera_distance};
    state.camera.target   = glm::vec3{0.0f, smoke_camera_target_height, 0.0f};
    state.camera.fov_y    = smoke_camera_fov_y;
    state.camera.near_z   = smoke_camera_near_z;
    state.camera.far_z    = smoke_camera_far_z;

    {
        const cpu_mesh cylinder_cpu_mesh = cpu_mesh::make_cylinder(
            smoke_cylinder_radius,
            smoke_cylinder_length,
            smoke_cylinder_circular_subdivision,
            smoke_cylinder_radial_subdivision);
        const std::vector<primary_meshing_simple_vertex> vertices = to_primary_vertices(cylinder_cpu_mesh);
        state.cylinder_mesh_handle                                = engine.upload_primary_mesh_blocking(vertices, cylinder_cpu_mesh.indices().data());
    }

    constexpr std::array<std::byte, 4> k_white_pixel{std::byte{255}, std::byte{255}, std::byte{255}, std::byte{255}};
    constexpr std::array<std::byte, 4> k_flat_normal_pixel{std::byte{128}, std::byte{128}, std::byte{255}, std::byte{255}};
    // The 1x1 white metallic-roughness fallback reads as fully metallic (B=1) and fully rough
    // (G=1); primary_pbr_material_factors' own default metallic_factor is also 1.0 (matching
    // glTF's spec default, sensible when real per-material factors override it, as they do for
    // the portable-generator asset). Left alone here, that makes a fully metallic surface with a
    // single directional light and no ambient/IBL specular term — everywhere but the direct
    // specular highlight renders pure black. Explicit dielectric factors give this purpose-built
    // stress-test material a normal diffuse+ambient response instead.
    state.cylinder_material = engine.upload_primary_material_blocking(
        {.width = 1, .height = 1, .pixels = k_white_pixel},
        {.width = 1, .height = 1, .pixels = k_flat_normal_pixel},
        {.width = 1, .height = 1, .pixels = k_white_pixel},
        {.metallic_factor = 0.0f, .roughness_factor = 0.6f});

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

auto render_tick(game_state&       state,
                 render_scene&     scene,
                 renderer&         engine,
                 rendered_window&  window,
                 float             alpha,
                 const dom_tree&   ui_tree,
                 const dom_render& ui_renderer) -> void {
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

    const render_submit_desc submit{
        .p_scene               = &scene,
        .lighting              = {.ambient_radiance            = {0.06f, 0.07f, 0.08f, 1.0f},
                                  .directional_light_direction = {-0.35f, -0.8f, -0.45f, 0.0f},
                                  .directional_light_radiance  = {1.15f, 1.08f, 0.96f, 0.0f}},
        .world_to_clip         = state.camera.world_to_clip(aspect),
        .camera_world_position = state.camera.position,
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
