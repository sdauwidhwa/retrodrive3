#include "engine/graphics/cpu/gltf.hpp"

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

#include <glm/ext/vector_float2.hpp>
#include <glm/ext/vector_float3.hpp>
#include <nlohmann/json.hpp>

namespace {

constexpr int gltf_component_unsigned_byte{5121};
constexpr int gltf_component_unsigned_short{5123};
constexpr int gltf_component_unsigned_int{5125};
constexpr int gltf_component_float{5126};

using json_value = nlohmann::json;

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

struct gltf_material {
    int base_color_texture{-1};
};

struct gltf_texture {
    int source{-1};
};

struct gltf_image {
    std::filesystem::path uri;
};

struct gltf_primitive {
    int                     positions{-1};
    int                     normals{-1};
    int                     texcoords{-1};
    int                     indices{-1};
    int                     material{-1};
    cpu_gltf_node_transform node_transform;
};

struct gltf_manifest {
    std::filesystem::path           directory;
    std::filesystem::path           buffer_uri;
    std::vector<gltf_buffer_view>   buffer_views;
    std::vector<gltf_accessor>      accessors;
    std::vector<gltf_material>      materials;
    std::vector<gltf_texture>       textures;
    std::vector<gltf_image>         images;
    std::vector<gltf_primitive>     primitives;
};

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
        throw std::runtime_error("glTF buffer accessor out of range");

    TValue value{};
    std::memcpy(&value, bytes.data() + byte_offset, sizeof(TValue));
    return value;
}

auto gltf_accessor_stride(const gltf_manifest& manifest, const gltf_accessor& accessor) -> std::size_t {
    if (accessor.buffer_view < 0 || static_cast<std::size_t>(accessor.buffer_view) >= manifest.buffer_views.size())
        throw std::runtime_error("glTF accessor bufferView out of range");

    const auto& view = manifest.buffer_views[static_cast<std::size_t>(accessor.buffer_view)];
    if (view.byte_stride != 0)
        return view.byte_stride;

    std::size_t component_size{};
    {
        // Resolve the byte size for one accessor component.
        switch (accessor.component_type) {
        case gltf_component_unsigned_byte:
            component_size = sizeof(std::uint8_t);
            break;
        case gltf_component_unsigned_short:
            component_size = sizeof(std::uint16_t);
            break;
        case gltf_component_unsigned_int:
            component_size = sizeof(std::uint32_t);
            break;
        case gltf_component_float:
            component_size = sizeof(float);
            break;
        default:
            throw std::runtime_error("unsupported glTF component type");
        }
    }

    std::size_t component_count{};
    {
        // Resolve the number of components in the accessor type.
        if (accessor.type == "SCALAR")
            component_count = 1;
        else if (accessor.type == "VEC2")
            component_count = 2;
        else if (accessor.type == "VEC3")
            component_count = 3;
        else if (accessor.type == "VEC4")
            component_count = 4;
        else
            throw std::runtime_error("unsupported glTF accessor type");
    }

    return component_size * component_count;
}

auto gltf_accessor_offset(const gltf_manifest& manifest, const gltf_accessor& accessor) -> std::size_t {
    if (accessor.buffer_view < 0 || static_cast<std::size_t>(accessor.buffer_view) >= manifest.buffer_views.size())
        throw std::runtime_error("glTF accessor bufferView out of range");

    return manifest.buffer_views[static_cast<std::size_t>(accessor.buffer_view)].byte_offset + accessor.byte_offset;
}

auto require_gltf_accessor(const gltf_manifest& manifest, int index) -> const gltf_accessor& {
    if (index < 0 || static_cast<std::size_t>(index) >= manifest.accessors.size())
        throw std::runtime_error("glTF accessor index out of range");
    return manifest.accessors[static_cast<std::size_t>(index)];
}

auto read_gltf_vec3(const gltf_manifest& manifest, std::span<const std::byte> bytes, int accessor_index, std::size_t index) -> glm::vec3 {
    const gltf_accessor& accessor = require_gltf_accessor(manifest, accessor_index);
    if (accessor.component_type != gltf_component_float || accessor.type != "VEC3")
        throw std::runtime_error("glTF accessor is not float VEC3");
    if (index >= accessor.count)
        throw std::runtime_error("glTF VEC3 accessor index out of range");

    struct packed_vec3 {
        float x;
        float y;
        float z;
    };
    const auto value = read_binary_value<packed_vec3>(bytes, gltf_accessor_offset(manifest, accessor) + index * gltf_accessor_stride(manifest, accessor));
    return {value.x, value.y, value.z};
}

auto parse_gltf_manifest(const std::filesystem::path& manifest_path) -> gltf_manifest {
    gltf_manifest manifest;
    manifest.directory = manifest_path.parent_path();

    const auto gltf_bytes = read_binary_file(manifest_path);
    const auto gltf_text  = std::string{reinterpret_cast<const char*>(gltf_bytes.data()), gltf_bytes.size()};
    const auto root       = json_value::parse(gltf_text);

    {
        // Read the external geometry buffer path.
        const auto& buffers = json_array(json_at(root, "buffers"), "buffers");
        if (buffers.empty())
            throw std::runtime_error("glTF has no buffers");
        manifest.buffer_uri = json_string(json_at(buffers.front(), "uri"), "buffer.uri");
    }

    {
        // Read buffer view ranges and strides.
        for (const json_value& value : json_array(json_at(root, "bufferViews"), "bufferViews")) {
            manifest.buffer_views.push_back({
                .byte_offset = json_to_size_or(json_find(value, "byteOffset"), 0, "bufferView.byteOffset"),
                .byte_length = json_to_size_or(json_find(value, "byteLength"), 0, "bufferView.byteLength"),
                .byte_stride = json_to_size_or(json_find(value, "byteStride"), 0, "bufferView.byteStride"),
            });
        }
    }

    {
        // Read accessors used by mesh attributes and indices.
        for (const json_value& value : json_array(json_at(root, "accessors"), "accessors")) {
            manifest.accessors.push_back({
                .buffer_view    = json_to_i32_or(json_find(value, "bufferView"), -1, "accessor.bufferView"),
                .byte_offset    = json_to_size_or(json_find(value, "byteOffset"), 0, "accessor.byteOffset"),
                .count          = json_to_u32(json_at(value, "count"), "accessor.count"),
                .component_type = json_to_i32_or(json_find(value, "componentType"), 0, "accessor.componentType"),
                .type           = json_string(json_at(value, "type"), "accessor.type"),
            });
        }
    }

    {
        // Read material base color texture references.
        if (const json_value* materials = json_find(root, "materials")) {
            for (const json_value& value : json_array(*materials, "materials")) {
                int texture_index{-1};
                if (const json_value* pbr = json_find(value, "pbrMetallicRoughness")) {
                    if (const json_value* texture = json_find(*pbr, "baseColorTexture"))
                        texture_index = json_to_i32_or(json_find(*texture, "index"), -1, "material.baseColorTexture.index");
                }
                manifest.materials.push_back({.base_color_texture = texture_index});
            }
        }
    }

    {
        // Read texture-to-image references.
        if (const json_value* textures = json_find(root, "textures")) {
            for (const json_value& value : json_array(*textures, "textures"))
                manifest.textures.push_back({.source = json_to_i32_or(json_find(value, "source"), -1, "texture.source")});
        }
    }

    {
        // Read image file paths.
        if (const json_value* images = json_find(root, "images")) {
            for (const json_value& value : json_array(*images, "images"))
                manifest.images.push_back({.uri = json_string(json_at(value, "uri"), "image.uri")});
        }
    }

    {
        // Read scene primitives and their node transforms.
        const int   scene_index = json_to_i32_or(json_find(root, "scene"), 0, "scene");
        const auto& scenes      = json_array(json_at(root, "scenes"), "scenes");
        const auto& nodes       = json_array(json_at(root, "nodes"), "nodes");
        const auto& meshes      = json_array(json_at(root, "meshes"), "meshes");
        if (scene_index < 0 || static_cast<std::size_t>(scene_index) >= scenes.size())
            throw std::runtime_error("glTF scene index out of range");

        for (const json_value& node_index_value : json_array(json_at(scenes[static_cast<std::size_t>(scene_index)], "nodes"), "scene.nodes")) {
            const auto node_index = static_cast<std::size_t>(json_to_u32(node_index_value, "scene.node"));
            if (node_index >= nodes.size())
                throw std::runtime_error("glTF node index out of range");

            const json_value& node       = nodes[node_index];
            const int         mesh_index = json_to_i32_or(json_find(node, "mesh"), -1, "node.mesh");
            if (mesh_index < 0)
                continue;
            if (static_cast<std::size_t>(mesh_index) >= meshes.size())
                throw std::runtime_error("node mesh index out of range");

            cpu_gltf_node_transform node_transform;
            {
                // Read optional node translation.
                if (const json_value* value = json_find(node, "translation")) {
                    const auto& items = json_array(*value, "node.translation");
                    if (items.size() != 3)
                        throw std::runtime_error("node.translation must have 3 components");
                    node_transform.translation = {
                        static_cast<float>(json_number(items[0], "node.translation")),
                        static_cast<float>(json_number(items[1], "node.translation")),
                        static_cast<float>(json_number(items[2], "node.translation")),
                    };
                }
            }

            {
                // Read optional node rotation.
                if (const json_value* value = json_find(node, "rotation")) {
                    const auto& items = json_array(*value, "node.rotation");
                    if (items.size() != 4)
                        throw std::runtime_error("node.rotation must have 4 components");
                    node_transform.rotation = {
                        static_cast<float>(json_number(items[3], "node.rotation")),
                        static_cast<float>(json_number(items[0], "node.rotation")),
                        static_cast<float>(json_number(items[1], "node.rotation")),
                        static_cast<float>(json_number(items[2], "node.rotation")),
                    };
                }
            }

            const auto& mesh = meshes[static_cast<std::size_t>(mesh_index)];
            for (const json_value& primitive : json_array(json_at(mesh, "primitives"), "mesh.primitives")) {
                const json_value& attributes = json_at(primitive, "attributes");
                manifest.primitives.push_back({
                    .positions      = json_to_i32_or(json_find(attributes, "POSITION"), -1, "primitive.POSITION"),
                    .normals        = json_to_i32_or(json_find(attributes, "NORMAL"), -1, "primitive.NORMAL"),
                    .texcoords      = json_to_i32_or(json_find(attributes, "TEXCOORD_0"), -1, "primitive.TEXCOORD_0"),
                    .indices        = json_to_i32_or(json_find(primitive, "indices"), -1, "primitive.indices"),
                    .material       = json_to_i32_or(json_find(primitive, "material"), -1, "primitive.material"),
                    .node_transform = node_transform,
                });
            }
        }
    }

    return manifest;
}

auto material_base_color_image(const gltf_manifest& manifest, int material_index) -> std::filesystem::path {
    if (material_index < 0 || static_cast<std::size_t>(material_index) >= manifest.materials.size())
        return {};

    const int texture_index = manifest.materials[static_cast<std::size_t>(material_index)].base_color_texture;
    if (texture_index < 0 || static_cast<std::size_t>(texture_index) >= manifest.textures.size())
        return {};

    const int image_index = manifest.textures[static_cast<std::size_t>(texture_index)].source;
    if (image_index < 0 || static_cast<std::size_t>(image_index) >= manifest.images.size())
        return {};

    return manifest.images[static_cast<std::size_t>(image_index)].uri;
}

} // namespace

auto load_gltf_scene(const std::filesystem::path& manifest_path) -> cpu_gltf_scene {
    const gltf_manifest manifest = parse_gltf_manifest(manifest_path);
    const auto          binary   = read_binary_file(manifest.directory / manifest.buffer_uri);
    const auto          bytes    = std::span<const std::byte>{binary.data(), binary.size()};

    cpu_gltf_scene scene;
    scene.directory = manifest.directory;
    scene.materials.reserve(manifest.materials.size());
    for (std::size_t material_index = 0; material_index < manifest.materials.size(); ++material_index)
        scene.materials.push_back({.base_color_image = material_base_color_image(manifest, static_cast<int>(material_index))});

    scene.primitives.reserve(manifest.primitives.size());
    for (const auto& primitive : manifest.primitives) {
        const gltf_accessor& positions = require_gltf_accessor(manifest, primitive.positions);
        const gltf_accessor& texcoords = require_gltf_accessor(manifest, primitive.texcoords);
        const gltf_accessor& indices   = require_gltf_accessor(manifest, primitive.indices);

        if (texcoords.component_type != gltf_component_float || texcoords.type != "VEC2")
            throw std::runtime_error("glTF accessor is not float VEC2");
        if (indices.type != "SCALAR")
            throw std::runtime_error("glTF index accessor is not scalar");

        const std::size_t texcoord_offset = gltf_accessor_offset(manifest, texcoords);
        const std::size_t texcoord_stride = gltf_accessor_stride(manifest, texcoords);
        const std::size_t index_offset    = gltf_accessor_offset(manifest, indices);
        const std::size_t index_stride    = gltf_accessor_stride(manifest, indices);

        struct packed_vec2 {
            float x;
            float y;
        };

        std::vector<primary_meshing_simple_vertex> vertices(positions.count);
        for (std::uint32_t index = 0; index < positions.count; ++index) {
            if (index >= texcoords.count)
                throw std::runtime_error("glTF VEC2 accessor index out of range");

            const auto texcoord_value = read_binary_value<packed_vec2>(bytes, texcoord_offset + index * texcoord_stride);
            vertices[index]           = {
                .position = read_gltf_vec3(manifest, bytes, primitive.positions, index),
                .normal   = read_gltf_vec3(manifest, bytes, primitive.normals, index),
                .texcoord = {texcoord_value.x, texcoord_value.y},
                .color    = {1.0f, 1.0f, 1.0f, 1.0f},
            };
        }

        std::vector<std::uint32_t> index_data(indices.count);
        for (std::uint32_t index = 0; index < indices.count; ++index) {
            const std::size_t offset = index_offset + index * index_stride;
            switch (indices.component_type) {
            case gltf_component_unsigned_byte:
                index_data[index] = read_binary_value<std::uint8_t>(bytes, offset);
                break;
            case gltf_component_unsigned_short:
                index_data[index] = read_binary_value<std::uint16_t>(bytes, offset);
                break;
            case gltf_component_unsigned_int:
                index_data[index] = read_binary_value<std::uint32_t>(bytes, offset);
                break;
            default:
                throw std::runtime_error("unsupported glTF index component type");
            }
        }

        scene.primitives.push_back({
            .vertices       = std::move(vertices),
            .indices        = std::move(index_data),
            .material       = primitive.material,
            .node_transform = primitive.node_transform,
        });
    }

    return scene;
}
