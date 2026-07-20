#include "app.hpp"
#include "engine/exception.hpp"
#include "engine/graphics/cpu/gltf.hpp"
#include "engine/graphics/cpu/image.hpp"
#include "engine/graphics/renderer.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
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
constexpr float         smoke_generator_scale{4.0f};
constexpr float         smoke_generator_rotation_speed{0.32f};
constexpr float         smoke_generator_floor_offset{-1.15f};
constexpr float         smoke_camera_fov_y{1.0471975512f};
constexpr float         smoke_camera_near_z{0.1f};
constexpr float         smoke_camera_far_z{100.0f};
constexpr float         smoke_material_metallic{0.08f};
constexpr float         smoke_material_roughness{0.72f};

auto make_portable_generator_transform(const cpu_gltf_node_transform& part, float elapsed) -> transform {
    const glm::quat root_rotation = glm::angleAxis(elapsed * smoke_generator_rotation_speed, glm::vec3{0.0f, 1.0f, 0.0f});
    return {
        .translation = glm::vec3{0.0f, smoke_generator_floor_offset, 0.0f}
          + root_rotation * (part.translation * smoke_generator_scale),
        .rotation    = root_rotation * part.rotation,
        .scale       = glm::vec3{smoke_generator_scale},
    };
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

    render_scene                          scene;
    std::vector<cpu_gltf_node_transform>  generator_parts;
    {
        // Load the portable generator glTF scene and upload its render assets.
        std::filesystem::path asset_dir;
        {
            // Resolve the portable generator asset directory.
            const std::array asset_names{
                "protable_generator",
                "portable_generator",
            };

            bool found_asset_dir{false};
            for (const auto& asset_root : paths.assets) {
                if (std::filesystem::exists(asset_root / "portable_generator.bin")) {
                    asset_dir       = asset_root;
                    found_asset_dir = true;
                    break;
                }

                for (const char* p_name : asset_names) {
                    const auto candidate = asset_root / p_name;
                    if (std::filesystem::exists(candidate / "portable_generator.bin")) {
                        asset_dir       = candidate;
                        found_asset_dir = true;
                        break;
                    }
                }

                if (found_asset_dir)
                    break;
            }

            if (!found_asset_dir)
                throw std::runtime_error("failed to find assets/portable_generator");
        }

        const cpu_gltf_scene asset = load_gltf_scene(asset_dir / "portable_generator_4k.gltf");
        scene.clear();
        generator_parts.reserve(asset.primitives.size());
        std::vector<handle_bindless_texture> material_textures(asset.materials.size());
        handle_bindless_texture              fallback_texture;
        {
            // Use a 1x1 white texture when a material has no base color image.
            const std::array<std::byte, 4> white{
                std::byte{255},
                std::byte{255},
                std::byte{255},
                std::byte{255},
            };
            fallback_texture = engine.upload_primary_texture_blocking(1, 1, white);
        }

        for (const auto& primitive : asset.primitives) {
            handle_bindless_texture texture = fallback_texture;
            {
                // Resolve and upload the material base color texture for this primitive.
                if (primitive.material >= 0 && static_cast<std::size_t>(primitive.material) < asset.materials.size()) {
                    const auto&              material       = asset.materials[static_cast<std::size_t>(primitive.material)];
                    handle_bindless_texture& cached_texture = material_textures[static_cast<std::size_t>(primitive.material)];
                    if (!cached_texture) {
                        if (!material.base_color_image.empty()) {
                            const auto image = cpu_image::load(asset.directory / material.base_color_image, 4);
                            cached_texture   = engine.upload_primary_texture_blocking(
                                static_cast<std::uint32_t>(image.width()),
                                static_cast<std::uint32_t>(image.height()),
                                std::as_bytes(image.pixels()));
                        } else {
                            cached_texture = fallback_texture;
                        }
                    }
                    texture = cached_texture;
                }
            }

            rendered_object_primary object;
            object.local_to_world                       = make_portable_generator_transform(primitive.node_transform, 0.0f);
            object.simple_mesh.mesh                     = engine.upload_primary_mesh_blocking(primitive.vertices, primitive.indices);
            object.simple_mesh.mesh_state               = render_asset_state::ready;
            object.simple_pbr.base_color_texture.handle = texture;
            object.simple_pbr.base_color_texture.state  = render_asset_state::ready;
            object.simple_pbr.base_color_factor         = {1.0f, 1.0f, 1.0f, 1.0f};
            object.simple_pbr.metallic_factor           = smoke_material_metallic;
            object.simple_pbr.roughness_factor          = smoke_material_roughness;
            scene.create_primary(object);
            generator_parts.push_back(primitive.node_transform);
        }
    }
    const auto start_time = smoke_clock::now();

    while (!window.wz_should_close()) {
        rendered_window::poll_events();

        {
            // Animate the portable generator parts.
            const auto elapsed = std::chrono::duration<float>(smoke_clock::now() - start_time).count();
            auto       objects = scene.primary_objects();
            const auto count   = std::min(objects.size(), generator_parts.size());
            for (std::size_t index = 0; index < count; ++index)
                objects[index].local_to_world = make_portable_generator_transform(generator_parts[index], elapsed);
        }

        {
            // Submit the smoke-test scene with fixed directional lighting.
            glm::mat4 world_to_clip{1.0f};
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

                const auto view = glm::lookAt(glm::vec3{0.0f, 0.6f, 6.2f}, glm::vec3{0.0f, 0.0f, 0.0f}, glm::vec3{0.0f, 1.0f, 0.0f});
                world_to_clip   = projection * view;
            }

            const render_submit_desc submit{
                .p_scene       = &scene,
                .lighting      = {.ambient_radiance            = {0.06f, 0.07f, 0.08f, 1.0f},
                                  .directional_light_direction = {-0.35f, -0.8f, -0.45f, 0.0f},
                                  .directional_light_radiance  = {1.15f, 1.08f, 0.96f, 0.0f}},
                .world_to_clip = world_to_clip,
            };
            engine.render_submit(submit);
        }
    }

    engine.wait_idle();
}
