#include "app.hpp"
#include "engine/exception.hpp"
#include "engine/graphics/cpu/mesh.hpp"
#include "engine/graphics/cpu/text.hpp"
#include "engine/graphics/renderer.hpp"
#include "engine/input/input_events.hpp"
#include "engine/physics/physics_world.hpp"
#include "engine/scene/game_object.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <random>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <glm/ext/matrix_transform.hpp>
#include <glm/ext/vector_float3.hpp>
#include <glm/gtc/quaternion.hpp>

namespace {

using smoke_clock = std::chrono::steady_clock;

std::unique_ptr<application> g_application;

constexpr std::uint32_t smoke_window_width{1280};
constexpr std::uint32_t smoke_window_height{720};

constexpr float smoke_camera_fov_y{1.0471975512f};
constexpr float smoke_camera_near_z{0.1f};
constexpr float smoke_camera_far_z{100.0f};
constexpr float smoke_camera_height{6.0f};
constexpr float smoke_camera_distance{10.0f};
constexpr float smoke_camera_target_height{0.5f};

constexpr float smoke_gravity{-9.81f};

// Fixed-timestep gameplay loop ("fix your timestep"): gameplay_tick always advances by exactly
// smoke_fixed_dt, decoupled from the render/display rate, so simulation behavior (physics,
// spawn/lifespan timing) is deterministic regardless of how fast frames actually render.
// smoke_max_frame_time clamps how much *real* time one rendered frame is allowed to feed into the
// accumulator, so a stall (e.g. a debugger pause) can't force a long burst of catch-up ticks that
// takes even longer to render, digging the delay deeper (the classic "spiral of death").
constexpr float smoke_fixed_dt{1.0f / 60.0f};
constexpr float smoke_max_frame_time{0.25f};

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

struct spawned_entry {
    handle_game_object object;
    float              expire_time;
};

// Everything a gameplay_tick reads/mutates: game_object_registry, physics, and the stress test's
// own spawner bookkeeping. render_scene stays a separate top-level object in run() (like
// physics_world and game_object_registry already are with each other) — it's the rendering-side
// bridge, not gameplay state itself.
struct gameplay_state {
    // Declared before physics so C++'s reverse member-destruction order tears physics down
    // first — the opposite order would leave rigid bodies referencing an already-freed shape
    // during physics_world's own teardown.
    std::unique_ptr<btCollisionShape> cylinder_shape;
    std::unique_ptr<btCollisionShape> ground_shape;

    game_object_registry object_registry;
    physics_world        physics;

    handle_mesh_asset           cylinder_mesh_handle;
    handle_primary_pbr_material cylinder_material;

    std::vector<spawned_entry>            spawned;
    std::mt19937                          rng{std::random_device{}()};
    std::uniform_real_distribution<float> lifespan_dist{smoke_lifespan_min, smoke_lifespan_max};
    std::uniform_real_distribution<float> spawn_offset_dist{-smoke_spawn_radius, smoke_spawn_radius};

    // Advanced by smoke_fixed_dt once per gameplay tick (not real frame time) — spawn interval
    // and lifespans are gameplay concepts, so they stay deterministic/frame-rate-independent.
    float elapsed{0.0f};
    float spawn_timer{0.0f};
};

// Uploads the shared cylinder mesh/material, builds the shared physics shapes, and seeds the
// static ground body — everything gameplay_tick's spawner needs but only has to be set up once.
// gameplay_state isn't returned by value on purpose: physics_world deletes its move constructor
// (see physics_world.hpp), so it's built in place via a reference instead of relying on NRVO.
auto initialize_gameplay_state(gameplay_state& state, renderer& engine) -> void {
    {
        const cpu_mesh cylinder_cpu_mesh = cpu_mesh::make_cylinder(
            smoke_cylinder_radius, smoke_cylinder_length, smoke_cylinder_circular_subdivision, smoke_cylinder_radial_subdivision);
        const std::vector<primary_meshing_simple_vertex> vertices = to_primary_vertices(cylinder_cpu_mesh);
        state.cylinder_mesh_handle = engine.upload_primary_mesh_blocking(vertices, cylinder_cpu_mesh.indices().data());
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
    state.ground_shape    = make_static_plane_shape(glm::vec3{0.0f, 1.0f, 0.0f}, 0.0f);

    state.physics.initialize(glm::vec3{0.0f, smoke_gravity, 0.0f});
    state.physics.create_rigid_body(state.ground_shape.get(), 0.0f, glm::vec3{0.0f}, glm::quat{1.0f, 0.0f, 0.0f, 0.0f});
}

// Fixed-rate simulation step: physics, the stress test's spawn/despawn churn (the actual pressure
// test on game_object_registry::destroy()/render_scene::flush_pending_destructions()), and the
// transform tree tick. Always called with fixed_dt == smoke_fixed_dt from run()'s accumulator
// loop — see the smoke_fixed_dt comment above for why. Never touches rendering directly beyond
// creating/destroying render_scene entries (the same bridging render_scene already provides).
auto gameplay_tick(gameplay_state& state, render_scene& scene, float fixed_dt) -> void {
    // Must run before anything below mutates local_transform for this tick — see
    // snapshot_previous_transforms's own comment.
    state.object_registry.snapshot_previous_transforms();

    state.physics.step(fixed_dt);

    state.elapsed += fixed_dt;
    state.spawn_timer += fixed_dt;
    while (state.spawn_timer >= smoke_spawn_interval) {
        state.spawn_timer -= smoke_spawn_interval;
        if (state.spawned.size() >= smoke_max_concurrent)
            continue;

        const glm::vec3 spawn_position{
            state.spawn_offset_dist(state.rng), smoke_spawn_height, state.spawn_offset_dist(state.rng)};

        rendered_object_primary object;
        object.simple_mesh.mesh           = state.cylinder_mesh_handle;
        object.simple_mesh.mesh_state     = render_asset_state::ready;
        object.simple_pbr.material.handle = state.cylinder_material;
        object.simple_pbr.material.state  = render_asset_state::ready;
        const handle_rendered_object_primary render_handle = scene.create_primary(object);

        // Seed local_transform/previous_local_transform with the real spawn pose (create()'s
        // `local` param sets both) rather than leaving them at the default identity — otherwise
        // the very next sync_physics_transforms would move local_transform to the spawn position
        // while previous_local_transform stayed at the origin, and the object would visibly fly
        // in from (0,0,0) on its first rendered frame instead of simply appearing.
        const handle_game_object cylinder_object = state.object_registry.create(transform{.translation = spawn_position});
        game_object*             p_object         = state.object_registry.get(cylinder_object);
        p_object->render_primary                  = render_handle;
        p_object->physics_body                    = state.physics.create_rigid_body(
            state.cylinder_shape.get(), smoke_cylinder_mass, spawn_position, glm::quat{1.0f, 0.0f, 0.0f, 0.0f});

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

// Runs once per rendered frame (variable rate) rather than once per gameplay tick (fixed rate):
// blends each object's transform toward its current gameplay-tick pose at fraction `alpha` of the
// tick still left in the accumulator, then submits. Camera/lighting are rebuilt fresh every call
// since they depend on the window's current extent, a per-render-frame concern.
auto render_tick(gameplay_state& state, render_scene& scene, renderer& engine, rendered_window& window, float alpha) -> void {
    state.object_registry.sync_render_transforms(scene, alpha);

    // Submit the stress-test scene with fixed directional lighting.
    const glm::vec3 camera_position{0.0f, smoke_camera_height, smoke_camera_distance};
    glm::mat4       world_to_clip{1.0f};
    {
        // Build the smoke-test camera matrix.
        const VkExtent2D extent = window.extent();
        const float      aspect = extent.height == 0 ? 1.0f : static_cast<float>(extent.width) / static_cast<float>(extent.height);

        glm::mat4 projection{0.0f};
        {
            // Build a right-handed reverse-Z projection; viewport state handles screen-space Y.
            const float tan_half_fov = std::tan(smoke_camera_fov_y * 0.5f);

            projection[0][0] = 1.0f / (aspect * tan_half_fov);
            projection[1][1] = 1.0f / tan_half_fov;
            projection[2][2] = smoke_camera_near_z / (smoke_camera_far_z - smoke_camera_near_z);
            projection[2][3] = -1.0f;
            projection[3][2] = (smoke_camera_far_z * smoke_camera_near_z) / (smoke_camera_far_z - smoke_camera_near_z);
        }

        const auto view =
            glm::lookAt(camera_position, glm::vec3{0.0f, smoke_camera_target_height, 0.0f}, glm::vec3{0.0f, 1.0f, 0.0f});
        world_to_clip = projection * view;
    }

    const render_submit_desc submit{
        .p_scene               = &scene,
        .lighting              = {.ambient_radiance            = {0.06f, 0.07f, 0.08f, 1.0f},
                                  .directional_light_direction = {-0.35f, -0.8f, -0.45f, 0.0f},
                                  .directional_light_radiance  = {1.15f, 1.08f, 0.96f, 0.0f}},
        .world_to_clip          = world_to_clip,
        .camera_world_position  = camera_position,
    };
    engine.render_submit(submit);
}

} // namespace

auto application::initialize(int argc, const char** argv) -> application& {
    if (g_application)
        throw std::logic_error("application is already initialized");

    g_application.reset(new application);
    g_application->parse_and_save_process_args(argc, argv);
    return *g_application;
}

auto application::instance() -> application& {
    if (!g_application)
        throw std::logic_error("application is not initialized");
    return *g_application;
}

auto application::wz_is_initialized() noexcept -> bool {
    return static_cast<bool>(g_application);
}

auto application::shutdown() noexcept -> void {
    g_application.reset();
}

void application::parse_and_save_process_args(int argc, const char** argv) {
    args.clear();
    args.reserve(argc);
    for (int i = 0; i < argc; i++)
        args.push_back(argv[i]);

    struct option_spec {
        std::string_view name;
        bool             takes_value;
        void             (*apply)(path_config&, std::string_view);
    };

    static constexpr std::array option_specs{
        option_spec{"--assets",     true, [](path_config& paths, std::string_view value) { paths.assets.emplace_back(value); }    },
        option_spec{"--shaders",    true, [](path_config& paths, std::string_view value) { paths.shaders.emplace_back(value); }   },
        option_spec{"--logs",       true, [](path_config& paths, std::string_view value) { paths.logs.emplace_back(value); }      },
        option_spec{"--config",     true, [](path_config& paths, std::string_view value) { paths.config.emplace_back(value); }    },
        option_spec{"--saved-game", true, [](path_config& paths, std::string_view value) { paths.saved_game.emplace_back(value); }},
    };

    paths = {};
    for (int next = 1; next < argc; ++next) {
        std::string_view argument  = args[next];
        const auto       separator = argument.find('=');
        const auto       option    = argument.substr(0, separator);

        const option_spec* spec = nullptr;
        for (const auto& candidate : option_specs) {
            if (candidate.name == option) {
                spec = &candidate;
                break;
            }
        }
        if (spec == nullptr)
            throw engine_exception(engine_error_code::unknown_application_option, args[next]);

        std::string_view value;
        if (spec->takes_value) {
            if (separator != std::string_view::npos) {
                value = argument.substr(separator + 1);
            } else if (++next < argc) {
                value = args[next];
            }
            if (value.empty())
                throw engine_exception(engine_error_code::application_option_value_missing, std::string(option));
        } else if (separator != std::string_view::npos) {
            throw engine_exception(engine_error_code::application_option_value_unexpected, std::string(option));
        }

        spec->apply(paths, value);
    }

    paths.fill_default();
}

void application::run() {
    paths.fill_default();

    rendered_window window;
    window.initialize(smoke_window_width, smoke_window_height, "RetroDrive - Smoke Test");
    // Smoke test for the input plumbing itself: logs every raw key/mouse/window event as it
    // fires. See install_input_event_logging's own comment for why this is safe to install
    // alongside rendered_window's existing framebuffer-resize callback.
    install_input_event_logging(window.native());

    renderer              engine;
    std::filesystem::path shader_dir;
    {
        // Resolve the shader source directory.
        for (const auto& candidate : paths.shaders) {
            if (std::filesystem::exists(candidate / "simple_object.vert.hlsl")) {
                shader_dir = candidate;
                break;
            }
        }

        if (shader_dir.empty())
            throw std::runtime_error("failed to find shader directory");
    }
    engine.initialize(window, shader_dir);

    render_scene scene;

    // Step 1 of bringing pipeline_simple back into the loop: a demo text label, feeding real
    // vertex data through it for the first time since app.cpp's rewrite for the physics stress
    // test. This is UI content, not gameplay state, so it lives here rather than in
    // gameplay_state — static for now; DOM-styled UI rects come later.
    {
        std::filesystem::path unifont_path;
        for (const auto& candidate : paths.assets) {
            if (std::filesystem::exists(candidate / "Unifont_Full_Map.png")) {
                unifont_path = candidate / "Unifont_Full_Map.png";
                break;
            }
        }
        if (unifont_path.empty())
            throw std::runtime_error("failed to find assets/Unifont_Full_Map.png");

        const ui_text_crude ui_text = ui_text_crude::load(unifont_path);
        // Nearest-neighbor: a monochrome bitmap font atlas has no business being blurred, and it
        // rules out cross-glyph bilinear bleeding structurally (see unifont_atlas::load's own UV
        // inset comment for the other half of that fix).
        const handle_bindless_texture atlas_texture =
            engine.upload_simple_texture_blocking(ui_text.atlas_width(), ui_text.atlas_height(), ui_text.atlas_pixels(), VK_FILTER_NEAREST);

        // Screen pixel coordinates now (see pipeline_simple's screen_to_clip) — origin top-left,
        // +X right, +Y down. 32px glyphs with the top-left corner 20px in from the screen edges.
        constexpr float         glyph_height_px{32.0f};
        const text_mesh_result text_mesh =
            ui_text.build_mesh(U"RetroDrive UI Test", glm::vec2{20.0f, 20.0f}, glyph_height_px, glm::vec4{1.0f, 1.0f, 1.0f, 1.0f});
        const handle_mesh_asset text_mesh_handle = engine.upload_simple_mesh_blocking(text_mesh.vertices, text_mesh.indices);

        rendered_object_simple text_object;
        text_object.mesh           = text_mesh_handle;
        text_object.mesh_state     = render_asset_state::ready;
        text_object.texture.handle = atlas_texture;
        text_object.texture.state  = render_asset_state::ready;
        text_object.color          = glm::vec4{1.0f, 1.0f, 1.0f, 1.0f};
        text_object.local_to_world = glm::mat4{1.0f}; // mesh vertices already carry the desired screen position
        scene.create_simple(text_object);
    }

    gameplay_state state;
    initialize_gameplay_state(state, engine);

    auto  last_time   = smoke_clock::now();
    float accumulator = 0.0f;

    while (!window.wz_should_close()) {
        rendered_window::poll_events();

        const auto  now        = smoke_clock::now();
        const float frame_time = std::min(std::chrono::duration<float>(now - last_time).count(), smoke_max_frame_time);
        last_time              = now;
        accumulator += frame_time;

        while (accumulator >= smoke_fixed_dt) {
            gameplay_tick(state, scene, smoke_fixed_dt);
            accumulator -= smoke_fixed_dt;
        }

        // Fraction of a gameplay tick still left in the accumulator — how far between the last
        // completed tick and the next one this render frame falls.
        const float alpha = accumulator / smoke_fixed_dt;
        render_tick(state, scene, engine, window, alpha);
    }

    engine.wait_idle();
}
