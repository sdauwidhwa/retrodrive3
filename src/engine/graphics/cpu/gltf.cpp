#include "engine/graphics/cpu/gltf.hpp"

#define CGLTF_IMPLEMENTATION
#include <cgltf.h>

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <glm/ext/matrix_float4x4.hpp>
#include <glm/ext/vector_float2.hpp>
#include <glm/ext/vector_float3.hpp>
#include <glm/geometric.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <glm/mat3x3.hpp>
#include <glm/matrix.hpp>

namespace {

auto resolve_image_uri(const cgltf_image* image) -> std::filesystem::path {
    if (!image || !image->uri)
        return {};

    const std::string_view uri{image->uri};
    if (uri.starts_with("data:"))
        return {};

    return uri;
}

auto texture_view_image_path(const cgltf_texture_view& view) -> std::filesystem::path {
    if (!view.texture || !view.texture->image)
        return {};
    return resolve_image_uri(view.texture->image);
}

auto find_attribute(const cgltf_primitive& primitive, cgltf_attribute_type type, cgltf_int set_index) -> const cgltf_accessor* {
    for (cgltf_size i = 0; i < primitive.attributes_count; ++i) {
        const cgltf_attribute& attribute = primitive.attributes[i];
        if (attribute.type == type && attribute.index == set_index)
            return attribute.data;
    }
    return nullptr;
}

auto decompose_trs(const glm::mat4& world_matrix) -> cpu_gltf_node_transform {
    cpu_gltf_node_transform result;
    result.translation = glm::vec3{world_matrix[3]};

    glm::vec3 basis_x{world_matrix[0]};
    glm::vec3 basis_y{world_matrix[1]};
    glm::vec3 basis_z{world_matrix[2]};
    result.scale = {glm::length(basis_x), glm::length(basis_y), glm::length(basis_z)};

    if (result.scale.x != 0.0f)
        basis_x /= result.scale.x;
    if (result.scale.y != 0.0f)
        basis_y /= result.scale.y;
    if (result.scale.z != 0.0f)
        basis_z /= result.scale.z;

    glm::mat3 rotation_matrix{basis_x, basis_y, basis_z};
    if (glm::determinant(rotation_matrix) < 0.0f) {
        // A negative determinant means the node hierarchy mirrors the mesh; fold the flip into scale.x
        // so the remaining basis is a pure rotation glm::quat_cast can represent.
        rotation_matrix[0] = -rotation_matrix[0];
        result.scale.x     = -result.scale.x;
    }
    result.rotation = glm::quat_cast(rotation_matrix);
    return result;
}

auto collect_mesh_nodes(const cgltf_node* node, std::vector<const cgltf_node*>& out) -> void {
    if (node->mesh)
        out.push_back(node);
    for (cgltf_size i = 0; i < node->children_count; ++i)
        collect_mesh_nodes(node->children[i], out);
}

// Populates per-vertex tangents for meshes that don't ship a TANGENT accessor, following
// Lengyel's method: accumulate per-triangle tangent/bitangent from position+UV deltas, then
// Gram-Schmidt orthogonalize against the vertex normal and derive handedness from the bitangent.
auto compute_tangents(std::vector<primary_meshing_simple_vertex>& vertices, std::span<const std::uint32_t> indices) -> void {
    std::vector<glm::vec3> tangent_sum(vertices.size(), glm::vec3{0.0f});
    std::vector<glm::vec3> bitangent_sum(vertices.size(), glm::vec3{0.0f});

    for (std::size_t triangle = 0; triangle + 2 < indices.size(); triangle += 3) {
        const std::uint32_t i0 = indices[triangle];
        const std::uint32_t i1 = indices[triangle + 1];
        const std::uint32_t i2 = indices[triangle + 2];

        const glm::vec3 edge1 = vertices[i1].position - vertices[i0].position;
        const glm::vec3 edge2 = vertices[i2].position - vertices[i0].position;
        const glm::vec2 duv1  = vertices[i1].texcoord - vertices[i0].texcoord;
        const glm::vec2 duv2  = vertices[i2].texcoord - vertices[i0].texcoord;

        const float denominator = duv1.x * duv2.y - duv2.x * duv1.y;
        if (std::abs(denominator) < 1e-12f)
            continue;
        const float inverse_denominator = 1.0f / denominator;

        const glm::vec3 tangent   = (edge1 * duv2.y - edge2 * duv1.y) * inverse_denominator;
        const glm::vec3 bitangent = (edge2 * duv1.x - edge1 * duv2.x) * inverse_denominator;

        for (const std::uint32_t vertex_index : {i0, i1, i2}) {
            tangent_sum[vertex_index]   += tangent;
            bitangent_sum[vertex_index] += bitangent;
        }
    }

    for (std::size_t i = 0; i < vertices.size(); ++i) {
        const glm::vec3& normal         = vertices[i].normal;
        glm::vec3        tangent        = tangent_sum[i] - normal * glm::dot(normal, tangent_sum[i]);
        const float      tangent_length = glm::length(tangent);
        tangent                         = tangent_length > 1e-8f ? tangent / tangent_length : glm::vec3{1.0f, 0.0f, 0.0f};

        const float handedness = glm::dot(glm::cross(normal, tangent), bitangent_sum[i]) < 0.0f ? -1.0f : 1.0f;
        vertices[i].tangent    = glm::vec4{tangent, handedness};
    }
}

} // namespace

auto load_gltf_scene(const std::filesystem::path& manifest_path) -> cpu_gltf_scene {
    cgltf_options options{};
    cgltf_data*   raw_data{nullptr};
    if (cgltf_parse_file(&options, manifest_path.string().c_str(), &raw_data) != cgltf_result_success)
        throw std::runtime_error("failed to parse glTF file: " + manifest_path.string());

    const std::unique_ptr<cgltf_data, decltype(&cgltf_free)> data{raw_data, &cgltf_free};

    if (cgltf_load_buffers(&options, data.get(), manifest_path.string().c_str()) != cgltf_result_success)
        throw std::runtime_error("failed to load glTF buffers: " + manifest_path.string());

    const cgltf_scene* scene_ptr = data->scene ? data->scene : (data->scenes_count > 0 ? &data->scenes[0] : nullptr);
    if (!scene_ptr)
        throw std::runtime_error("glTF file has no scene: " + manifest_path.string());

    cpu_gltf_scene scene;
    scene.directory = manifest_path.parent_path();

    scene.materials.reserve(data->materials_count);
    for (cgltf_size material_index = 0; material_index < data->materials_count; ++material_index) {
        const cgltf_material&               material = data->materials[material_index];
        const cgltf_pbr_metallic_roughness& pbr      = material.pbr_metallic_roughness;
        scene.materials.push_back({
            .base_color_image         = texture_view_image_path(pbr.base_color_texture),
            .normal_image             = texture_view_image_path(material.normal_texture),
            .metallic_roughness_image = texture_view_image_path(pbr.metallic_roughness_texture),
            .base_color_factor        = {pbr.base_color_factor[0], pbr.base_color_factor[1], pbr.base_color_factor[2], pbr.base_color_factor[3]},
            .metallic_factor          = pbr.metallic_factor,
            .roughness_factor         = pbr.roughness_factor,
            .normal_scale             = material.normal_texture.scale,
        });
    }

    std::vector<const cgltf_node*> mesh_nodes;
    for (cgltf_size i = 0; i < scene_ptr->nodes_count; ++i)
        collect_mesh_nodes(scene_ptr->nodes[i], mesh_nodes);

    for (const cgltf_node* node : mesh_nodes) {
        glm::mat4 world_matrix;
        cgltf_node_transform_world(node, glm::value_ptr(world_matrix));
        const cpu_gltf_node_transform node_transform = decompose_trs(world_matrix);

        const cgltf_mesh& mesh = *node->mesh;
        for (cgltf_size primitive_index = 0; primitive_index < mesh.primitives_count; ++primitive_index) {
            const cgltf_primitive& primitive = mesh.primitives[primitive_index];
            if (primitive.type != cgltf_primitive_type_triangles)
                continue;

            const cgltf_accessor* positions = find_attribute(primitive, cgltf_attribute_type_position, 0);
            const cgltf_accessor* normals   = find_attribute(primitive, cgltf_attribute_type_normal, 0);
            const cgltf_accessor* texcoords = find_attribute(primitive, cgltf_attribute_type_texcoord, 0);
            const cgltf_accessor* tangents  = find_attribute(primitive, cgltf_attribute_type_tangent, 0);
            if (!positions || !normals || !texcoords)
                throw std::runtime_error("glTF primitive is missing POSITION, NORMAL, or TEXCOORD_0");

            const bool wz_has_source_tangents = tangents != nullptr;

            std::vector<primary_meshing_simple_vertex> vertices(positions->count);
            for (cgltf_size vertex_index = 0; vertex_index < positions->count; ++vertex_index) {
                glm::vec3 position{};
                glm::vec3 normal{0.0f, 0.0f, 1.0f};
                glm::vec2 texcoord{};
                glm::vec4 tangent{1.0f, 0.0f, 0.0f, 1.0f};
                cgltf_accessor_read_float(positions, vertex_index, &position.x, 3);
                cgltf_accessor_read_float(normals, vertex_index, &normal.x, 3);
                cgltf_accessor_read_float(texcoords, vertex_index, &texcoord.x, 2);
                if (wz_has_source_tangents)
                    cgltf_accessor_read_float(tangents, vertex_index, &tangent.x, 4);

                vertices[vertex_index] = {
                    .position   = position,
                    .normal     = normal,
                    .tangent    = tangent,
                    .texcoord   = texcoord,
                    .tint_rgba8 = {255, 255, 255, 255},
                };
            }

            std::vector<std::uint32_t> index_data;
            if (primitive.indices) {
                index_data.resize(primitive.indices->count);
                for (cgltf_size i = 0; i < primitive.indices->count; ++i)
                    index_data[i] = static_cast<std::uint32_t>(cgltf_accessor_read_index(primitive.indices, i));
            } else {
                // Unindexed primitives draw vertices in sequence; synthesize identity indices.
                index_data.resize(positions->count);
                for (std::uint32_t i = 0; i < static_cast<std::uint32_t>(positions->count); ++i)
                    index_data[i] = i;
            }

            if (!wz_has_source_tangents)
                compute_tangents(vertices, index_data);

            const int material_index = primitive.material ? static_cast<int>(primitive.material - data->materials) : -1;

            scene.primitives.push_back({
                .vertices       = std::move(vertices),
                .indices        = std::move(index_data),
                .material       = material_index,
                .node_transform = node_transform,
            });
        }
    }

    return scene;
}
