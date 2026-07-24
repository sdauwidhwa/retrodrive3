#include "app.hpp"
#include "engine/exception.hpp"
#include "engine/graphics/cpu/mesh.hpp"
#include "engine/graphics/renderer.hpp"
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
constexpr float smoke_max_frame_dt{0.05f}; // clamp dt so a stall doesn't destabilize the physics step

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
constexpr float smoke_lifespan_max{5.0f};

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

    render_scene         scene;
    game_object_registry object_registry;

    // Shared render mesh/material for every spawned cylinder — spawn/destroy churn below only
    // ever touches the lightweight per-instance game_object/rendered_object_primary/rigid body,
    // never mesh/material data.
    handle_mesh_asset cylinder_mesh_handle;
    {
        const cpu_mesh cylinder_cpu_mesh = cpu_mesh::make_cylinder(
            smoke_cylinder_radius, smoke_cylinder_length, smoke_cylinder_circular_subdivision, smoke_cylinder_radial_subdivision);
        const std::vector<primary_meshing_simple_vertex> vertices = to_primary_vertices(cylinder_cpu_mesh);
        cylinder_mesh_handle = engine.upload_primary_mesh_blocking(vertices, cylinder_cpu_mesh.indices().data());
    }

    constexpr std::array<std::byte, 4> k_white_pixel{std::byte{255}, std::byte{255}, std::byte{255}, std::byte{255}};
    constexpr std::array<std::byte, 4> k_flat_normal_pixel{std::byte{128}, std::byte{128}, std::byte{255}, std::byte{255}};
    const handle_primary_pbr_material cylinder_material = engine.upload_primary_material_blocking(
        {.width = 1, .height = 1, .pixels = k_white_pixel},
        {.width = 1, .height = 1, .pixels = k_flat_normal_pixel},
        {.width = 1, .height = 1, .pixels = k_white_pixel});

    // Shapes are declared before physics_world so C++'s reverse local-destruction order tears the
    // world (and every body referencing these shapes) down first — the opposite order would
    // leave rigid bodies referencing an already-freed shape during physics_world's own teardown.
    auto cylinder_shape = make_cylinder_shape(smoke_cylinder_radius, smoke_cylinder_length * 0.5f);
    auto ground_shape    = make_static_plane_shape(glm::vec3{0.0f, 1.0f, 0.0f}, 0.0f);

    physics_world physics;
    physics.initialize(glm::vec3{0.0f, smoke_gravity, 0.0f});
    physics.create_rigid_body(ground_shape.get(), 0.0f, glm::vec3{0.0f}, glm::quat{1.0f, 0.0f, 0.0f, 0.0f});

    struct spawned_entry {
        handle_game_object object;
        float              expire_time;
    };
    std::vector<spawned_entry> spawned;

    std::mt19937                          rng{std::random_device{}()};
    std::uniform_real_distribution<float> lifespan_dist{smoke_lifespan_min, smoke_lifespan_max};
    std::uniform_real_distribution<float> spawn_offset_dist{-smoke_spawn_radius, smoke_spawn_radius};

    auto  last_time   = smoke_clock::now();
    float elapsed     = 0.0f;
    float spawn_timer = 0.0f;

    while (!window.wz_should_close()) {
        rendered_window::poll_events();

        const auto  now = smoke_clock::now();
        const float dt  = std::min(std::chrono::duration<float>(now - last_time).count(), smoke_max_frame_dt);
        last_time       = now;
        elapsed += dt;

        physics.step(dt);

        // Spawner: this — sustained create/destroy churn under a random 1-3s lifespan per
        // object — is the actual pressure test on game_object_registry::destroy() /
        // render_scene::flush_pending_destructions().
        spawn_timer += dt;
        while (spawn_timer >= smoke_spawn_interval) {
            spawn_timer -= smoke_spawn_interval;
            if (spawned.size() >= smoke_max_concurrent)
                continue;

            const glm::vec3 spawn_position{spawn_offset_dist(rng), smoke_spawn_height, spawn_offset_dist(rng)};

            rendered_object_primary object;
            object.simple_mesh.mesh           = cylinder_mesh_handle;
            object.simple_mesh.mesh_state     = render_asset_state::ready;
            object.simple_pbr.material.handle = cylinder_material;
            object.simple_pbr.material.state  = render_asset_state::ready;
            const handle_rendered_object_primary render_handle = scene.create_primary(object);

            const handle_game_object cylinder_object = object_registry.create();
            game_object*             p_object         = object_registry.get(cylinder_object);
            p_object->render_primary                  = render_handle;
            p_object->physics_body                    = physics.create_rigid_body(
                cylinder_shape.get(), smoke_cylinder_mass, spawn_position, glm::quat{1.0f, 0.0f, 0.0f, 0.0f});

            spawned.push_back({.object = cylinder_object, .expire_time = elapsed + lifespan_dist(rng)});
        }

        object_registry.sync_physics_transforms(physics);
        object_registry.tick();
        object_registry.sync_render_transforms(scene);

        for (std::size_t i = 0; i < spawned.size();) {
            if (elapsed >= spawned[i].expire_time) {
                object_registry.destroy(spawned[i].object, scene, physics);
                spawned[i] = spawned.back();
                spawned.pop_back();
            } else {
                ++i;
            }
        }

        {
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
    }

    engine.wait_idle();
}
