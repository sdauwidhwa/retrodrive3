#include "app.hpp"
#include "engine/exception.hpp"
#include "engine/graphics/cpu/gltf.hpp"
#include "engine/graphics/cpu/image.hpp"
#include "engine/graphics/renderer.hpp"
#include "engine/scene/game_object.hpp"

#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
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

// Local transform of one glTF part relative to the generator's root game_object; the root's own
// spin (see application::run()) composes with this through game_object_registry::tick() instead
// of being folded in by hand here.
auto make_generator_part_local_transform(const cpu_gltf_node_transform& part) -> transform {
    return {
        .translation = part.translation * smoke_generator_scale,
        .rotation    = part.rotation,
        .scale       = smoke_generator_scale * part.scale,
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

    render_scene         scene;
    game_object_registry object_registry;
    handle_game_object   generator_root;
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
        generator_root = object_registry.create();

        struct material_cache_entry {
            handle_primary_pbr_material material;
            bool                        loaded{false};
        };
        std::vector<material_cache_entry> material_cache(asset.materials.size());

        constexpr std::array<std::byte, 4> k_white_pixel{std::byte{255}, std::byte{255}, std::byte{255}, std::byte{255}};
        constexpr std::array<std::byte, 4> k_flat_normal_pixel{std::byte{128}, std::byte{128}, std::byte{255}, std::byte{255}};

        // Builds an upload descriptor for a material image slot, falling back to a 1x1 constant
        // texture when the glTF material has no image in that slot; `storage` keeps the loaded
        // pixels alive for the duration of the (synchronous) upload call.
        const auto resolve_texture_desc = [&](const std::filesystem::path& relative_path,
                                              std::span<const std::byte>   fallback_pixel,
                                              std::optional<cpu_image>&    storage) -> texture_rgba8_desc {
            if (relative_path.empty())
                return {.width = 1, .height = 1, .pixels = fallback_pixel};

            storage.emplace(cpu_image::load(asset.directory / relative_path, 4));
            return {
                .width  = static_cast<std::uint32_t>(storage->width()),
                .height = static_cast<std::uint32_t>(storage->height()),
                .pixels = std::as_bytes(storage->pixels()),
            };
        };

        const handle_primary_pbr_material fallback_material = engine.upload_primary_material_blocking(
            {.width = 1, .height = 1, .pixels = k_white_pixel},
            {.width = 1, .height = 1, .pixels = k_flat_normal_pixel},
            {.width = 1, .height = 1, .pixels = k_white_pixel});

        for (const auto& primitive : asset.primitives) {
            handle_primary_pbr_material material = fallback_material;
            {
                // Resolve and upload this primitive's material (textures + factors), caching by
                // material index — factors now travel with the material itself so the resolve
                // pass can fetch them by material_id instead of them being baked per object.
                if (primitive.material >= 0 && static_cast<std::size_t>(primitive.material) < asset.materials.size()) {
                    const auto&           gltf_material = asset.materials[static_cast<std::size_t>(primitive.material)];
                    material_cache_entry& cache_entry   = material_cache[static_cast<std::size_t>(primitive.material)];
                    if (!cache_entry.loaded) {
                        std::optional<cpu_image> base_color_image;
                        std::optional<cpu_image> normal_image;
                        std::optional<cpu_image> metallic_roughness_image;
                        const texture_rgba8_desc base_color_desc =
                            resolve_texture_desc(gltf_material.base_color_image, k_white_pixel, base_color_image);
                        const texture_rgba8_desc normal_desc = resolve_texture_desc(gltf_material.normal_image, k_flat_normal_pixel, normal_image);
                        const texture_rgba8_desc metallic_roughness_desc =
                            resolve_texture_desc(gltf_material.metallic_roughness_image, k_white_pixel, metallic_roughness_image);

                        const primary_pbr_material_factors factors{
                            .base_color_factor = gltf_material.base_color_factor,
                            .metallic_factor    = gltf_material.metallic_factor,
                            .roughness_factor   = gltf_material.roughness_factor,
                            .normal_scale       = gltf_material.normal_scale,
                        };
                        cache_entry.material = engine.upload_primary_material_blocking(base_color_desc, normal_desc, metallic_roughness_desc, factors);
                        cache_entry.loaded   = true;
                    }
                    material = cache_entry.material;
                }
            }

            rendered_object_primary object;
            object.simple_mesh.mesh           = engine.upload_primary_mesh_blocking(primitive.vertices, primitive.indices);
            object.simple_mesh.mesh_state     = render_asset_state::ready;
            object.simple_pbr.material.handle = material;
            object.simple_pbr.material.state  = render_asset_state::ready;
            const handle_rendered_object_primary render_handle = scene.create_primary(object);

            const handle_game_object part =
                object_registry.create(make_generator_part_local_transform(primitive.node_transform), generator_root);
            object_registry.get(part)->render_primary = render_handle;
        }
    }
    const auto start_time = smoke_clock::now();

    while (!window.wz_should_close()) {
        rendered_window::poll_events();

        {
            // Spin the whole generator around Y by rotating the tree root; every part's world
            // transform is derived from this through object_registry::tick().
            const auto elapsed = std::chrono::duration<float>(smoke_clock::now() - start_time).count();
            if (game_object* p_root = object_registry.get(generator_root)) {
                p_root->local_transform.translation = glm::vec3{0.0f, smoke_generator_floor_offset, 0.0f};
                p_root->local_transform.rotation    = glm::angleAxis(elapsed * smoke_generator_rotation_speed, glm::vec3{0.0f, 1.0f, 0.0f});
            }
            object_registry.tick();
            object_registry.sync_render_transforms(scene);
        }

        {
            // Submit the smoke-test scene with fixed directional lighting.
            const glm::vec3 camera_position{0.0f, 0.6f, 6.2f};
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

                const auto view = glm::lookAt(camera_position, glm::vec3{0.0f, 0.0f, 0.0f}, glm::vec3{0.0f, 1.0f, 0.0f});
                world_to_clip   = projection * view;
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
