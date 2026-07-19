#include "app.hpp"
#include "engine/graphics/cpu/image.hpp"
#include "engine/graphics/renderer.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <ios>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include <glm/ext/matrix_clip_space.hpp>
#include <glm/ext/matrix_transform.hpp>
#include <glm/ext/vector_float3.hpp>
#include <glm/ext/vector_float4.hpp>
#include <glm/gtc/quaternion.hpp>

namespace {

using smoke_clock = std::chrono::steady_clock;

struct portable_generator_part {
    glm::vec3 translation{0.0f, 0.0f, 0.0f};
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
};

struct portable_generator_accessor {
    std::size_t   byte_offset{0};
    std::uint32_t count{0};
};

struct portable_generator_primitive {
    portable_generator_accessor positions;
    portable_generator_accessor normals;
    portable_generator_accessor texcoords;
    portable_generator_accessor indices;
    portable_generator_part     part;
};

auto portable_generator_directory(const path_config& paths) -> std::filesystem::path {
    const std::array asset_names{
        "protable_generator",
        "portable_generator",
    };

    for (const auto& asset_root : paths.assets) {
        if (std::filesystem::exists(asset_root / "portable_generator.bin"))
            return asset_root;

        for (const char* p_name : asset_names) {
            const auto candidate = asset_root / p_name;
            if (std::filesystem::exists(candidate / "portable_generator.bin"))
                return candidate;
        }
    }

    throw std::runtime_error("failed to find assets/portable_generator");
}

auto shader_directory(const path_config& paths) -> std::filesystem::path {
    for (const auto& candidate : paths.shaders) {
        if (std::filesystem::exists(candidate / "simple_object.vert.hlsl"))
            return candidate;
    }

    throw std::runtime_error("failed to find shader directory");
}

auto read_binary_file(const std::filesystem::path& path) -> std::vector<std::byte> {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file)
        throw std::runtime_error("failed to open " + path.string());

    const auto size = file.tellg();
    if (size < 0)
        throw std::runtime_error("failed to size " + path.string());

    std::vector<std::byte> bytes(static_cast<std::size_t>(size));
    file.seekg(0, std::ios::beg);
    if (!bytes.empty())
        file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (!file)
        throw std::runtime_error("failed to read " + path.string());
    return bytes;
}

template <typename TValue>
auto read_binary_value(std::span<const std::byte> bytes, std::size_t byte_offset) -> TValue {
    if (byte_offset > bytes.size() || sizeof(TValue) > bytes.size() - byte_offset)
        throw std::runtime_error("portable_generator.bin accessor out of range");

    TValue value{};
    std::memcpy(&value, bytes.data() + byte_offset, sizeof(TValue));
    return value;
}

auto read_binary_vec2(std::span<const std::byte> bytes, std::size_t byte_offset, std::size_t index) -> glm::vec2 {
    struct packed_vec2 {
        float x;
        float y;
    };
    const auto value = read_binary_value<packed_vec2>(bytes, byte_offset + index * sizeof(packed_vec2));
    return {value.x, value.y};
}

auto read_binary_vec3(std::span<const std::byte> bytes, std::size_t byte_offset, std::size_t index) -> glm::vec3 {
    struct packed_vec3 {
        float x;
        float y;
        float z;
    };
    const auto value = read_binary_value<packed_vec3>(bytes, byte_offset + index * sizeof(packed_vec3));
    return {value.x, value.y, value.z};
}

auto make_portable_generator_transform(const portable_generator_part& part, float elapsed) -> transform {
    constexpr float scale{4.0f};
    const glm::quat root_rotation = glm::angleAxis(elapsed * 0.32f, glm::vec3{0.0f, 1.0f, 0.0f});
    return {
        .translation = glm::vec3{0.0f, -1.15f, 0.0f} + root_rotation * (part.translation * scale),
        .rotation    = root_rotation * part.rotation,
        .scale       = glm::vec3{scale},
    };
}

auto create_portable_generator_scene(renderer& engine, render_scene& scene, const path_config& paths) -> std::vector<portable_generator_part> {
    const glm::quat identity{1.0f, 0.0f, 0.0f, 0.0f};
    const glm::quat panel_rotation{0.9946793913841248f, -0.10301912575960159f, 0.0f, 0.0f};
    const std::array<portable_generator_primitive, 5> primitives{
        portable_generator_primitive{{0, 24191}, {290292, 24191}, {580584, 24191}, {774112, 78735}, {{0.0f, 0.0f, 0.0f}, identity}},
        portable_generator_primitive{{931584, 60}, {932304, 60}, {933024, 60}, {933504, 162}, {{0.0f, 0.0f, 0.0f}, identity}},
        portable_generator_primitive{
            {933828, 43},
            {934344, 43},
            {934860, 43},
            {935204, 114},
            {{0.09225182980298996f, 0.41630613803863525f, 0.2403021901845932f}, panel_rotation}},
        portable_generator_primitive{
            {935432, 50},
            {936032, 50},
            {936632, 50},
            {937032, 96},
            {{-0.260182648897171f, 0.4379270672798157f, 0.23846513032913208f}, identity}},
        portable_generator_primitive{
            {937224, 64},
            {937992, 64},
            {938760, 64},
            {939272, 150},
            {{0.01236033532768488f, 0.4290839433670044f, 0.23424559831619263f}, panel_rotation}},
    };

    const auto asset_dir = portable_generator_directory(paths);
    const auto binary    = read_binary_file(asset_dir / "portable_generator.bin");
    const auto albedo    = cpu_image::load(asset_dir / "textures" / "portable_generator_diff_4k.jpg", 4);
    const auto texture   = engine.upload_primary_texture_blocking(
        static_cast<std::uint32_t>(albedo.width()),
        static_cast<std::uint32_t>(albedo.height()),
        std::as_bytes(albedo.pixels()));

    scene.clear();
    std::vector<portable_generator_part> parts;
    parts.reserve(primitives.size());
    const auto bytes = std::span<const std::byte>{binary.data(), binary.size()};

    for (const auto& primitive : primitives) {
        std::vector<primary_meshing_simple_vertex> vertices(primitive.positions.count);
        for (std::uint32_t index = 0; index < primitive.positions.count; ++index) {
            vertices[index] = {
                .position = read_binary_vec3(bytes, primitive.positions.byte_offset, index),
                .normal   = read_binary_vec3(bytes, primitive.normals.byte_offset, index),
                .texcoord = read_binary_vec2(bytes, primitive.texcoords.byte_offset, index),
                .color    = {1.0f, 1.0f, 1.0f, 1.0f},
            };
        }

        std::vector<std::uint32_t> indices(primitive.indices.count);
        for (std::uint32_t index = 0; index < primitive.indices.count; ++index)
            indices[index] = read_binary_value<std::uint16_t>(bytes, primitive.indices.byte_offset + index * sizeof(std::uint16_t));

        rendered_object_primary object;
        object.local_to_world                         = make_portable_generator_transform(primitive.part, 0.0f);
        object.simple_mesh.mesh                       = engine.upload_primary_mesh_blocking(vertices, indices);
        object.simple_mesh.mesh_state                 = render_asset_state::ready;
        object.simple_pbr.base_color_texture.handle   = texture;
        object.simple_pbr.base_color_texture.state    = render_asset_state::ready;
        object.simple_pbr.base_color_factor           = {1.0f, 1.0f, 1.0f, 1.0f};
        object.simple_pbr.metallic_factor             = 0.08f;
        object.simple_pbr.roughness_factor            = 0.72f;
        scene.create_primary(object);
        parts.push_back(primitive.part);
    }

    return parts;
}

auto update_portable_generator_scene(render_scene& scene, std::span<const portable_generator_part> parts, smoke_clock::time_point start_time) -> void {
    const auto elapsed = std::chrono::duration<float>(smoke_clock::now() - start_time).count();
    auto       objects = scene.primary_objects();
    const auto count   = std::min(objects.size(), parts.size());
    for (std::size_t index = 0; index < count; ++index)
        objects[index].local_to_world = make_portable_generator_transform(parts[index], elapsed);
}

auto smoke_world_to_clip(VkExtent2D extent) -> glm::mat4 {
    const float aspect = extent.height == 0 ? 1.0f : static_cast<float>(extent.width) / static_cast<float>(extent.height);
    glm::mat4   projection = glm::perspective(1.0471975512f, aspect, 0.1f, 100.0f);
    projection[1][1] *= -1.0f;

    const glm::mat4 view = glm::lookAt(glm::vec3{0.0f, 0.6f, 6.2f}, glm::vec3{0.0f, 0.0f, 0.0f}, glm::vec3{0.0f, 1.0f, 0.0f});
    return projection * view;
}

} // namespace

static application singleton_instace;

auto application::instance() -> application& {
    return singleton_instace;
}

void application::run() {
    paths.fill_default();

    rendered_window window;
    window.initialize(1280, 720, "RetroDrive - Smoke Test");

    renderer engine;
    engine.initialize(window, shader_directory(paths));

    render_scene scene;
    const auto generator_parts = create_portable_generator_scene(engine, scene, paths);
    const auto start_time = smoke_clock::now();

    while (!window.wz_should_close()) {
        rendered_window::poll_events();
        update_portable_generator_scene(scene, generator_parts, start_time);

        const render_submit_desc submit{
            .p_scene       = &scene,
            .lighting      = {.ambient_radiance = {0.06f, 0.07f, 0.08f, 1.0f},
                              .directional_light_direction = {-0.35f, -0.8f, -0.45f, 0.0f},
                              .directional_light_radiance = {1.15f, 1.08f, 0.96f, 0.0f}},
            .world_to_clip = smoke_world_to_clip(window.extent()),
        };
        engine.render_submit(submit);
    }

    engine.wait_idle();
}
