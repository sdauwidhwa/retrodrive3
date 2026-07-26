#include "app.hpp"
#include "engine/exception.hpp"
#include "engine/graphics/cpu/mesh.hpp"
#include "engine/graphics/renderer.hpp"
#include "engine/input/input_state.hpp"
#include "engine/input/ui_action_map.hpp"
#include "engine/log/log.hpp"
#include "engine/log/log_sink.hpp"
#include "engine/perf/zone_marker.hpp"
#include "engine/perf/zone_ring.hpp"
#include "engine/physics/physics_world.hpp"
#include "engine/scene/game_object.hpp"
#include "engine/ui/dom_interaction.hpp"
#include "engine/ui/dom_layout.hpp"
#include "engine/ui/dom_node.hpp"
#include "engine/ui/dom_render.hpp"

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

#include <fmt/format.h>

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

// Fixed-rate simulation step: physics, the stress test's spawn/despawn churn (the actual pressure
// test on game_object_registry::destroy()/render_scene::flush_pending_destructions()), and the
// transform tree tick. Always called with fixed_dt == smoke_fixed_dt from run()'s accumulator
// loop — see the smoke_fixed_dt comment above for why. Never touches rendering directly beyond
// creating/destroying render_scene entries (the same bridging render_scene already provides).
auto gameplay_tick(gameplay_state& state, render_scene& scene, float fixed_dt) -> void {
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

// Runs once per rendered frame (variable rate) rather than once per gameplay tick (fixed rate):
// blends each object's transform toward its current gameplay-tick pose at fraction `alpha` of the
// tick still left in the accumulator, then submits. Camera/lighting are rebuilt fresh every call
// since they depend on the window's current extent, a per-render-frame concern.
auto render_tick(gameplay_state&   state,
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
        .world_to_clip         = world_to_clip,
        .camera_world_position = camera_position,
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

    // Both the log and perf systems write per-thread files under the same logs directory (see
    // path_config::fill_default) — the one deliberate point of overlap between two otherwise
    // separate components. Must happen before anything else could plausibly log/record a zone.
    set_log_directory(paths.logs.front());
    set_perf_dump_directory(paths.logs.front());
    log_info("RetroDrive starting up (logs/perf directory: {})", paths.logs.front().string());

    rendered_window window;
    window.initialize(smoke_window_width, smoke_window_height, "RetroDrive - Smoke Test");

    input_state ui_input;
    install_input_state(window.native(), ui_input);
    const ui_action_map ui_actions = make_default_ui_action_map();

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

    // Demo UI content: a small focusable/clickable panel with a wrapped text label — first real
    // content through the DOM tree/layout/render/interaction stack, replacing the single-line
    // ui_text_crude demo this used to be. Static for now (built once here rather than driven by
    // gameplay), same as the label it replaces was.
    dom_render ui_renderer;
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

        ui_renderer.initialize(engine, unifont_path);
    }

    dom_tree        ui_tree;
    handle_dom_node demo_panel;
    {
        // Root: no visible background, just an offset (top/left padding) so its content doesn't
        // sit flush against the window edge — screen pixel coordinates, origin top-left, +X
        // right, +Y down, matching pipeline_simple's screen_to_clip.
        dom_style root_style;
        root_style.padding_left = 20.0f;
        root_style.padding_top  = 20.0f;
        ui_tree.set_root(ui_tree.create_box(root_style));

        dom_style panel_style;
        panel_style.width_mode       = dom_size_mode::fixed;
        panel_style.width            = 340.0f;
        panel_style.padding_left     = 16.0f;
        panel_style.padding_right    = 16.0f;
        panel_style.padding_top      = 16.0f;
        panel_style.padding_bottom   = 16.0f;
        panel_style.background_color = {0.1f, 0.12f, 0.16f, 0.85f};
        panel_style.wz_focusable     = true;
        demo_panel                   = ui_tree.create_box(panel_style, ui_tree.root());

        dom_text_style label_text_style;
        label_text_style.glyph_height = 24.0f;
        // Fixed panel width (340px, minus padding) is narrow enough that this sentence wraps
        // across multiple lines — exercising word-wrap for real rather than just fitting on one.
        ui_tree.create_text(U"RetroDrive UI Test — click or Tab+Enter this panel", label_text_style, {}, demo_panel);

        if (dom_node* p_panel = ui_tree.get(demo_panel))
            p_panel->on_click = [] { fmt::print("UI: panel clicked!\n"); };
    }

    dom_interaction_state ui_interaction;

    gameplay_state state;
    initialize_gameplay_state(state, engine);

    auto  last_time   = smoke_clock::now();
    float accumulator = 0.0f;

    while (!window.wz_should_close()) {
        // Must run before poll_events() so callbacks firing during that poll populate this
        // frame's press/release edges rather than being cleared again before anything reads them
        // (see input_state::new_frame's own comment).
        ui_input.new_frame();
        rendered_window::poll_events();

        const auto  now         = smoke_clock::now();
        const float frame_time  = std::min(std::chrono::duration<float>(now - last_time).count(), smoke_max_frame_time);
        last_time               = now;
        accumulator            += frame_time;

        while (accumulator >= smoke_fixed_dt) {
            gameplay_tick(state, scene, smoke_fixed_dt);
            accumulator -= smoke_fixed_dt;
        }

        // UI reacts every render frame (not throttled to the fixed gameplay tick rate above) —
        // layout first (so hit-testing below sees this frame's computed_position/computed_size),
        // then interaction.
        const VkExtent2D window_extent = window.extent();
        layout_tree(
            ui_tree,
            ui_tree.root(),
            glm::vec2{static_cast<float>(window_extent.width), static_cast<float>(window_extent.height)},
            ui_renderer.atlas());
        ui_interaction.update(ui_tree, ui_tree.root(), ui_input, ui_actions);

        // Fraction of a gameplay tick still left in the accumulator — how far between the last
        // completed tick and the next one this render frame falls.
        const float alpha = accumulator / smoke_fixed_dt;
        render_tick(state, scene, engine, window, alpha, ui_tree, ui_renderer);
    }

    engine.wait_idle();

    log_info("RetroDrive shutting down");
    // Explicit dump on the main thread, in addition to the automatic one zone_ring's destructor
    // already does at thread exit — this one runs while the process is still definitely healthy,
    // rather than racing whatever else happens during static/thread_local teardown order at exit.
    zone_ring::instance().dump_to_json();
}
