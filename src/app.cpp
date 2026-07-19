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
#include <string_view>
#include <vector>

#include <glm/ext/matrix_transform.hpp>
#include <glm/ext/vector_float3.hpp>
#include <glm/ext/vector_float4.hpp>
#include <glm/gtc/quaternion.hpp>
#include <nlohmann/json.hpp>

namespace {

using smoke_clock = std::chrono::steady_clock;

constexpr int gltf_component_unsigned_byte{5121};
constexpr int gltf_component_unsigned_short{5123};
constexpr int gltf_component_unsigned_int{5125};
constexpr int gltf_component_float{5126};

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

using json_value = nlohmann::json;

auto json_find(const json_value& value, std::string_view key) -> const json_value* {
    if (!value.is_object())
        return nullptr;

    const auto iterator = value.find(std::string{key});
    if (iterator == value.end())
        return nullptr;
    return &*iterator;
}

auto json_at(const json_value& value, std::string_view key) -> const json_value& {
    if (const json_value* found = json_find(value, key))
        return *found;
    throw std::runtime_error("missing JSON key: " + std::string(key));
}

auto json_array(const json_value& value, std::string_view context) -> const json_value& {
    if (!value.is_array())
        throw std::runtime_error(std::string(context) + " is not a JSON array");
    return value;
}

auto json_number(const json_value& value, std::string_view context) -> double {
    if (!value.is_number())
        throw std::runtime_error(std::string(context) + " is not a JSON number");
    return value.get<double>();
}

auto json_string(const json_value& value, std::string_view context) -> const std::string& {
    if (!value.is_string())
        throw std::runtime_error(std::string(context) + " is not a JSON string");
    return value.get_ref<const std::string&>();
}

auto json_to_u32(const json_value& value, std::string_view context) -> std::uint32_t {
    const double number = json_number(value, context);
    if (number < 0.0)
        throw std::runtime_error(std::string(context) + " is negative");
    return static_cast<std::uint32_t>(number);
}

auto json_to_i32_or(const json_value* value, int fallback, std::string_view context) -> int {
    if (!value)
        return fallback;
    return static_cast<int>(json_number(*value, context));
}

auto json_to_size_or(const json_value* value, std::size_t fallback, std::string_view context) -> std::size_t {
    if (!value)
        return fallback;
    const double number = json_number(*value, context);
    if (number < 0.0)
        throw std::runtime_error(std::string(context) + " is negative");
    return static_cast<std::size_t>(number);
}

auto json_to_vec3_or(const json_value* value, glm::vec3 fallback, std::string_view context) -> glm::vec3 {
    if (!value)
        return fallback;

    const auto& items = json_array(*value, context);
    if (items.size() != 3)
        throw std::runtime_error(std::string(context) + " must have 3 components");
    return {
        static_cast<float>(json_number(items[0], context)),
        static_cast<float>(json_number(items[1], context)),
        static_cast<float>(json_number(items[2], context)),
    };
}

auto json_to_quat_or(const json_value* value, glm::quat fallback, std::string_view context) -> glm::quat {
    if (!value)
        return fallback;

    const auto& items = json_array(*value, context);
    if (items.size() != 4)
        throw std::runtime_error(std::string(context) + " must have 4 components");
    return {
        static_cast<float>(json_number(items[3], context)),
        static_cast<float>(json_number(items[0], context)),
        static_cast<float>(json_number(items[1], context)),
        static_cast<float>(json_number(items[2], context)),
    };
}

struct portable_generator_part {
    glm::vec3 translation{0.0f, 0.0f, 0.0f};
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
};

struct gltf_buffer_view {
    std::size_t byte_offset{0};
    std::size_t byte_length{0};
    std::size_t byte_stride{0};
};

struct gltf_accessor {
    int           buffer_view{-1};
    std::size_t   byte_offset{0};
    std::uint32_t count{0};
    int           component_type{0};
    std::string   type;
};

struct portable_generator_primitive {
    int                     positions{-1};
    int                     normals{-1};
    int                     texcoords{-1};
    int                     indices{-1};
    int                     material{-1};
    portable_generator_part part;
};

struct gltf_material {
    int base_color_texture{-1};
};

struct gltf_texture {
    int source{-1};
};

struct gltf_image {
    std::filesystem::path uri;
};

struct portable_generator_asset {
    std::filesystem::path                     directory;
    std::filesystem::path                     buffer_uri;
    std::vector<gltf_buffer_view>             buffer_views;
    std::vector<gltf_accessor>                accessors;
    std::vector<gltf_material>                materials;
    std::vector<gltf_texture>                 textures;
    std::vector<gltf_image>                   images;
    std::vector<portable_generator_primitive> primitives;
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

auto read_text_file(const std::filesystem::path& path) -> std::string {
    const auto bytes = read_binary_file(path);
    return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}

auto parse_gltf_buffer_views(const json_value& root) -> std::vector<gltf_buffer_view> {
    std::vector<gltf_buffer_view> result;
    for (const json_value& value : json_array(json_at(root, "bufferViews"), "bufferViews")) {
        result.push_back({
            .byte_offset = json_to_size_or(json_find(value, "byteOffset"), 0, "bufferView.byteOffset"),
            .byte_length = json_to_size_or(json_find(value, "byteLength"), 0, "bufferView.byteLength"),
            .byte_stride = json_to_size_or(json_find(value, "byteStride"), 0, "bufferView.byteStride"),
        });
    }
    return result;
}

auto parse_gltf_accessors(const json_value& root) -> std::vector<gltf_accessor> {
    std::vector<gltf_accessor> result;
    for (const json_value& value : json_array(json_at(root, "accessors"), "accessors")) {
        result.push_back({
            .buffer_view    = json_to_i32_or(json_find(value, "bufferView"), -1, "accessor.bufferView"),
            .byte_offset    = json_to_size_or(json_find(value, "byteOffset"), 0, "accessor.byteOffset"),
            .count          = json_to_u32(json_at(value, "count"), "accessor.count"),
            .component_type = json_to_i32_or(json_find(value, "componentType"), 0, "accessor.componentType"),
            .type           = json_string(json_at(value, "type"), "accessor.type"),
        });
    }
    return result;
}

auto parse_gltf_materials(const json_value& root) -> std::vector<gltf_material> {
    std::vector<gltf_material> result;
    const json_value* materials = json_find(root, "materials");
    if (!materials)
        return result;

    for (const json_value& value : json_array(*materials, "materials")) {
        int texture_index{-1};
        if (const json_value* pbr = json_find(value, "pbrMetallicRoughness")) {
            if (const json_value* texture = json_find(*pbr, "baseColorTexture"))
                texture_index = json_to_i32_or(json_find(*texture, "index"), -1, "material.baseColorTexture.index");
        }
        result.push_back({.base_color_texture = texture_index});
    }
    return result;
}

auto parse_gltf_textures(const json_value& root) -> std::vector<gltf_texture> {
    std::vector<gltf_texture> result;
    const json_value* textures = json_find(root, "textures");
    if (!textures)
        return result;

    for (const json_value& value : json_array(*textures, "textures"))
        result.push_back({.source = json_to_i32_or(json_find(value, "source"), -1, "texture.source")});
    return result;
}

auto parse_gltf_images(const json_value& root) -> std::vector<gltf_image> {
    std::vector<gltf_image> result;
    const json_value* images = json_find(root, "images");
    if (!images)
        return result;

    for (const json_value& value : json_array(*images, "images"))
        result.push_back({.uri = json_string(json_at(value, "uri"), "image.uri")});
    return result;
}

auto parse_gltf_buffer_uri(const json_value& root) -> std::filesystem::path {
    const auto& buffers = json_array(json_at(root, "buffers"), "buffers");
    if (buffers.empty())
        throw std::runtime_error("glTF has no buffers");
    return json_string(json_at(buffers.front(), "uri"), "buffer.uri");
}

auto append_node_primitives(const json_value& root, const json_value& node, std::vector<portable_generator_primitive>& output) -> void {
    const int mesh_index = json_to_i32_or(json_find(node, "mesh"), -1, "node.mesh");
    if (mesh_index < 0)
        return;

    const auto& meshes = json_array(json_at(root, "meshes"), "meshes");
    if (static_cast<std::size_t>(mesh_index) >= meshes.size())
        throw std::runtime_error("node mesh index out of range");

    const portable_generator_part part{
        .translation = json_to_vec3_or(json_find(node, "translation"), {0.0f, 0.0f, 0.0f}, "node.translation"),
        .rotation    = json_to_quat_or(json_find(node, "rotation"), {1.0f, 0.0f, 0.0f, 0.0f}, "node.rotation"),
    };

    const auto& mesh = meshes[static_cast<std::size_t>(mesh_index)];
    for (const json_value& primitive : json_array(json_at(mesh, "primitives"), "mesh.primitives")) {
        const json_value& attributes = json_at(primitive, "attributes");
        output.push_back({
            .positions = json_to_i32_or(json_find(attributes, "POSITION"), -1, "primitive.POSITION"),
            .normals   = json_to_i32_or(json_find(attributes, "NORMAL"), -1, "primitive.NORMAL"),
            .texcoords = json_to_i32_or(json_find(attributes, "TEXCOORD_0"), -1, "primitive.TEXCOORD_0"),
            .indices   = json_to_i32_or(json_find(primitive, "indices"), -1, "primitive.indices"),
            .material  = json_to_i32_or(json_find(primitive, "material"), -1, "primitive.material"),
            .part      = part,
        });
    }
}

auto parse_gltf_primitives(const json_value& root) -> std::vector<portable_generator_primitive> {
    const int scene_index = json_to_i32_or(json_find(root, "scene"), 0, "scene");
    const auto& scenes    = json_array(json_at(root, "scenes"), "scenes");
    const auto& nodes     = json_array(json_at(root, "nodes"), "nodes");
    if (scene_index < 0 || static_cast<std::size_t>(scene_index) >= scenes.size())
        throw std::runtime_error("glTF scene index out of range");

    std::vector<portable_generator_primitive> result;
    for (const json_value& node_index_value : json_array(json_at(scenes[static_cast<std::size_t>(scene_index)], "nodes"), "scene.nodes")) {
        const auto node_index = static_cast<std::size_t>(json_to_u32(node_index_value, "scene.node"));
        if (node_index >= nodes.size())
            throw std::runtime_error("glTF node index out of range");
        append_node_primitives(root, nodes[node_index], result);
    }
    return result;
}

auto load_portable_generator_asset(const std::filesystem::path& asset_dir) -> portable_generator_asset {
    const std::string gltf_text = read_text_file(asset_dir / "portable_generator_4k.gltf");
    const json_value  root      = json_value::parse(gltf_text);
    return {
        .directory    = asset_dir,
        .buffer_uri   = parse_gltf_buffer_uri(root),
        .buffer_views = parse_gltf_buffer_views(root),
        .accessors    = parse_gltf_accessors(root),
        .materials    = parse_gltf_materials(root),
        .textures     = parse_gltf_textures(root),
        .images       = parse_gltf_images(root),
        .primitives   = parse_gltf_primitives(root),
    };
}

template <typename TValue>
auto read_binary_value(std::span<const std::byte> bytes, std::size_t byte_offset) -> TValue {
    if (byte_offset > bytes.size() || sizeof(TValue) > bytes.size() - byte_offset)
        throw std::runtime_error("portable_generator.bin accessor out of range");

    TValue value{};
    std::memcpy(&value, bytes.data() + byte_offset, sizeof(TValue));
    return value;
}

auto gltf_component_size(int component_type) -> std::size_t {
    switch (component_type) {
    case gltf_component_unsigned_byte:
        return sizeof(std::uint8_t);
    case gltf_component_unsigned_short:
        return sizeof(std::uint16_t);
    case gltf_component_unsigned_int:
        return sizeof(std::uint32_t);
    case gltf_component_float:
        return sizeof(float);
    default:
        throw std::runtime_error("unsupported glTF component type");
    }
}

auto gltf_type_components(const std::string& type) -> std::size_t {
    if (type == "SCALAR")
        return 1;
    if (type == "VEC2")
        return 2;
    if (type == "VEC3")
        return 3;
    if (type == "VEC4")
        return 4;
    throw std::runtime_error("unsupported glTF accessor type");
}

auto gltf_accessor_stride(const portable_generator_asset& asset, const gltf_accessor& accessor) -> std::size_t {
    if (accessor.buffer_view < 0 || static_cast<std::size_t>(accessor.buffer_view) >= asset.buffer_views.size())
        throw std::runtime_error("glTF accessor bufferView out of range");

    const auto& view = asset.buffer_views[static_cast<std::size_t>(accessor.buffer_view)];
    if (view.byte_stride != 0)
        return view.byte_stride;
    return gltf_component_size(accessor.component_type) * gltf_type_components(accessor.type);
}

auto gltf_accessor_offset(const portable_generator_asset& asset, const gltf_accessor& accessor) -> std::size_t {
    if (accessor.buffer_view < 0 || static_cast<std::size_t>(accessor.buffer_view) >= asset.buffer_views.size())
        throw std::runtime_error("glTF accessor bufferView out of range");

    return asset.buffer_views[static_cast<std::size_t>(accessor.buffer_view)].byte_offset + accessor.byte_offset;
}

auto require_gltf_accessor(const portable_generator_asset& asset, int index) -> const gltf_accessor& {
    if (index < 0 || static_cast<std::size_t>(index) >= asset.accessors.size())
        throw std::runtime_error("glTF accessor index out of range");
    return asset.accessors[static_cast<std::size_t>(index)];
}

auto read_gltf_vec2(const portable_generator_asset& asset, std::span<const std::byte> bytes, int accessor_index, std::size_t index) -> glm::vec2 {
    const gltf_accessor& accessor = require_gltf_accessor(asset, accessor_index);
    if (accessor.component_type != gltf_component_float || accessor.type != "VEC2")
        throw std::runtime_error("glTF accessor is not float VEC2");
    if (index >= accessor.count)
        throw std::runtime_error("glTF VEC2 accessor index out of range");

    struct packed_vec2 {
        float x;
        float y;
    };
    const auto value = read_binary_value<packed_vec2>(bytes, gltf_accessor_offset(asset, accessor) + index * gltf_accessor_stride(asset, accessor));
    return {value.x, value.y};
}

auto read_gltf_vec3(const portable_generator_asset& asset, std::span<const std::byte> bytes, int accessor_index, std::size_t index) -> glm::vec3 {
    const gltf_accessor& accessor = require_gltf_accessor(asset, accessor_index);
    if (accessor.component_type != gltf_component_float || accessor.type != "VEC3")
        throw std::runtime_error("glTF accessor is not float VEC3");
    if (index >= accessor.count)
        throw std::runtime_error("glTF VEC3 accessor index out of range");

    struct packed_vec3 {
        float x;
        float y;
        float z;
    };
    const auto value = read_binary_value<packed_vec3>(bytes, gltf_accessor_offset(asset, accessor) + index * gltf_accessor_stride(asset, accessor));
    return {value.x, value.y, value.z};
}

auto read_gltf_index(const portable_generator_asset& asset, std::span<const std::byte> bytes, int accessor_index, std::size_t index) -> std::uint32_t {
    const gltf_accessor& accessor = require_gltf_accessor(asset, accessor_index);
    if (accessor.type != "SCALAR")
        throw std::runtime_error("glTF index accessor is not scalar");
    if (index >= accessor.count)
        throw std::runtime_error("glTF index accessor index out of range");

    const std::size_t offset = gltf_accessor_offset(asset, accessor) + index * gltf_accessor_stride(asset, accessor);
    switch (accessor.component_type) {
    case gltf_component_unsigned_byte:
        return read_binary_value<std::uint8_t>(bytes, offset);
    case gltf_component_unsigned_short:
        return read_binary_value<std::uint16_t>(bytes, offset);
    case gltf_component_unsigned_int:
        return read_binary_value<std::uint32_t>(bytes, offset);
    default:
        throw std::runtime_error("unsupported glTF index component type");
    }
}

auto make_portable_generator_transform(const portable_generator_part& part, float elapsed) -> transform {
    const glm::quat root_rotation = glm::angleAxis(elapsed * smoke_generator_rotation_speed, glm::vec3{0.0f, 1.0f, 0.0f});
    return {
        .translation = glm::vec3{0.0f, smoke_generator_floor_offset, 0.0f}
          + root_rotation * (part.translation * smoke_generator_scale),
        .rotation    = root_rotation * part.rotation,
        .scale       = glm::vec3{smoke_generator_scale},
    };
}

auto upload_white_texture(renderer& engine) -> handle_bindless_texture {
    const std::array<std::byte, 4> white{
        std::byte{255},
        std::byte{255},
        std::byte{255},
        std::byte{255},
    };
    return engine.upload_primary_texture_blocking(1, 1, white);
}

auto image_index_for_material(const portable_generator_asset& asset, int material_index) -> int {
    if (material_index < 0 || static_cast<std::size_t>(material_index) >= asset.materials.size())
        return -1;

    const int texture_index = asset.materials[static_cast<std::size_t>(material_index)].base_color_texture;
    if (texture_index < 0 || static_cast<std::size_t>(texture_index) >= asset.textures.size())
        return -1;

    return asset.textures[static_cast<std::size_t>(texture_index)].source;
}

auto texture_for_material(renderer& engine,
                          const portable_generator_asset& asset,
                          int material_index,
                          std::vector<handle_bindless_texture>& image_textures,
                          handle_bindless_texture fallback_texture) -> handle_bindless_texture {
    const int image_index = image_index_for_material(asset, material_index);
    if (image_index < 0 || static_cast<std::size_t>(image_index) >= asset.images.size())
        return fallback_texture;

    handle_bindless_texture& texture = image_textures[static_cast<std::size_t>(image_index)];
    if (texture)
        return texture;

    const auto image = cpu_image::load(asset.directory / asset.images[static_cast<std::size_t>(image_index)].uri, 4);
    texture = engine.upload_primary_texture_blocking(
        static_cast<std::uint32_t>(image.width()),
        static_cast<std::uint32_t>(image.height()),
        std::as_bytes(image.pixels()));
    return texture;
}

auto create_portable_generator_scene(renderer& engine, render_scene& scene, const path_config& paths) -> std::vector<portable_generator_part> {
    const auto asset_dir = portable_generator_directory(paths);
    const auto asset     = load_portable_generator_asset(asset_dir);
    const auto binary    = read_binary_file(asset.directory / asset.buffer_uri);

    scene.clear();
    std::vector<portable_generator_part> parts;
    parts.reserve(asset.primitives.size());
    std::vector<handle_bindless_texture> image_textures(asset.images.size());
    const auto fallback_texture = upload_white_texture(engine);
    const auto bytes            = std::span<const std::byte>{binary.data(), binary.size()};

    for (const auto& primitive : asset.primitives) {
        const gltf_accessor& positions = require_gltf_accessor(asset, primitive.positions);
        const gltf_accessor& indices   = require_gltf_accessor(asset, primitive.indices);
        std::vector<primary_meshing_simple_vertex> vertices(positions.count);
        for (std::uint32_t index = 0; index < positions.count; ++index) {
            vertices[index] = {
                .position = read_gltf_vec3(asset, bytes, primitive.positions, index),
                .normal   = read_gltf_vec3(asset, bytes, primitive.normals, index),
                .texcoord = read_gltf_vec2(asset, bytes, primitive.texcoords, index),
                .color    = {1.0f, 1.0f, 1.0f, 1.0f},
            };
        }

        std::vector<std::uint32_t> index_data(indices.count);
        for (std::uint32_t index = 0; index < indices.count; ++index)
            index_data[index] = read_gltf_index(asset, bytes, primitive.indices, index);

        const handle_bindless_texture texture = texture_for_material(engine, asset, primitive.material, image_textures, fallback_texture);

        rendered_object_primary object;
        object.local_to_world                       = make_portable_generator_transform(primitive.part, 0.0f);
        object.simple_mesh.mesh                     = engine.upload_primary_mesh_blocking(vertices, index_data);
        object.simple_mesh.mesh_state               = render_asset_state::ready;
        object.simple_pbr.base_color_texture.handle = texture;
        object.simple_pbr.base_color_texture.state  = render_asset_state::ready;
        object.simple_pbr.base_color_factor         = {1.0f, 1.0f, 1.0f, 1.0f};
        object.simple_pbr.metallic_factor           = smoke_material_metallic;
        object.simple_pbr.roughness_factor          = smoke_material_roughness;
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

auto reverse_z_perspective(float fov_y, float aspect, float z_near, float z_far) -> glm::mat4 {
    const float tan_half_fov = std::tan(fov_y * 0.5f);

    glm::mat4 projection{0.0f};
    projection[0][0] = 1.0f / (aspect * tan_half_fov);
    projection[1][1] = 1.0f / tan_half_fov;
    projection[2][2] = z_near / (z_far - z_near);
    projection[2][3] = -1.0f;
    projection[3][2] = (z_far * z_near) / (z_far - z_near);
    return projection;
}

auto smoke_world_to_clip(VkExtent2D extent) -> glm::mat4 {
    const float aspect     = extent.height == 0 ? 1.0f : static_cast<float>(extent.width) / static_cast<float>(extent.height);
    const auto  projection = reverse_z_perspective(smoke_camera_fov_y, aspect, smoke_camera_near_z, smoke_camera_far_z);
    const auto  view       = glm::lookAt(glm::vec3{0.0f, 0.6f, 6.2f}, glm::vec3{0.0f, 0.0f, 0.0f}, glm::vec3{0.0f, 1.0f, 0.0f});
    return projection * view;
}

auto smoke_lighting() -> lighting_frame_data {
    return {
        .ambient_radiance            = {0.06f, 0.07f, 0.08f, 1.0f},
        .directional_light_direction = {-0.35f, -0.8f, -0.45f, 0.0f},
        .directional_light_radiance  = {1.15f, 1.08f, 0.96f, 0.0f},
    };
}

} // namespace

static application singleton_instace;

auto application::instance() -> application& {
    return singleton_instace;
}

void application::run() {
    paths.fill_default();

    rendered_window window;
    window.initialize(smoke_window_width, smoke_window_height, "RetroDrive - Smoke Test");

    renderer engine;
    engine.initialize(window, shader_directory(paths));

    render_scene scene;
    const auto   generator_parts = create_portable_generator_scene(engine, scene, paths);
    const auto   start_time      = smoke_clock::now();

    while (!window.wz_should_close()) {
        rendered_window::poll_events();
        update_portable_generator_scene(scene, generator_parts, start_time);

        const render_submit_desc submit{
            .p_scene       = &scene,
            .lighting      = smoke_lighting(),
            .world_to_clip = smoke_world_to_clip(window.extent()),
        };
        engine.render_submit(submit);
    }

    engine.wait_idle();
}
