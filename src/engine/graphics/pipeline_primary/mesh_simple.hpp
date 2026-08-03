#pragma once

#include "engine/graphics/render_common.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>

#include <glm/ext/vector_float2.hpp>
#include <glm/ext/vector_float3.hpp>
#include <glm/ext/vector_float4.hpp>

// Per-vertex terrain materials refer to the renderer's transient bindless atlas slot, never a
// saved terrain material ID. This sentinel preserves the existing object-level material path for
// ordinary meshes. Terrain extraction must duplicate vertices at categorical material boundaries
// so every triangle's three material_slot values agree.
inline constexpr std::uint16_t k_primary_material_from_object{0xFFFFu};
inline constexpr std::uint32_t k_primary_material_slot_count{512u};

struct primary_meshing_simple_vertex {
    glm::vec3                   position{};
    glm::vec3                   normal{0.0f, 0.0f, 1.0f};
    glm::vec4                   tangent{1.0f, 0.0f, 0.0f, 1.0f};
    glm::vec2                   texcoord{};
    std::array<std::uint8_t, 4> tint_rgba8{255, 255, 255, 255};
    std::uint16_t               material_slot{k_primary_material_from_object};
    std::uint16_t               reserved{0};
};

enum class primary_mesh_validation_error : std::uint8_t {
    none,
    empty_vertices,
    too_many_vertices,
    too_many_indices,
    invalid_material_dependency,
    duplicate_material_dependency,
    material_slot_overflow,
    unpinned_material_slot,
    nonfinite_vertex_attribute,
    non_triangle_elements,
    index_out_of_range,
    mixed_triangle_materials,
};

// Pure CPU validation shared by blocking and deferred uploads. Material-pool liveness is checked
// separately by pipeline_primary on the render thread; this helper verifies that every categorical
// slot has an explicitly owned dependency with the same sparse index.
inline auto validate_primary_mesh_cpu(std::span<const primary_meshing_simple_vertex> vertices,
                                      std::span<const std::uint32_t>                 indices               = {},
                                      std::span<const handle_primary_pbr_material>   material_dependencies = {}) noexcept
    -> primary_mesh_validation_error {
    if (vertices.empty())
        return primary_mesh_validation_error::empty_vertices;
    if (vertices.size() > std::numeric_limits<std::uint32_t>::max())
        return primary_mesh_validation_error::too_many_vertices;
    if (indices.size() > std::numeric_limits<std::uint32_t>::max())
        return primary_mesh_validation_error::too_many_indices;

    std::array<bool, k_primary_material_slot_count> pinned_slots{};
    for (handle_primary_pbr_material dependency : material_dependencies) {
        if (!dependency || dependency.index >= k_primary_material_slot_count)
            return primary_mesh_validation_error::invalid_material_dependency;
        if (pinned_slots[dependency.index])
            return primary_mesh_validation_error::duplicate_material_dependency;
        pinned_slots[dependency.index] = true;
    }

    const auto wz_finite = [](const primary_meshing_simple_vertex& vertex) noexcept {
        for (int component = 0; component < 3; ++component) {
            if (!std::isfinite(vertex.position[component]) || !std::isfinite(vertex.normal[component]))
                return false;
        }
        for (int component = 0; component < 4; ++component) {
            if (!std::isfinite(vertex.tangent[component]))
                return false;
        }
        return std::isfinite(vertex.texcoord.x) && std::isfinite(vertex.texcoord.y);
    };

    for (const primary_meshing_simple_vertex& vertex : vertices) {
        if (!wz_finite(vertex))
            return primary_mesh_validation_error::nonfinite_vertex_attribute;
        if (vertex.material_slot == k_primary_material_from_object)
            continue;
        if (vertex.material_slot >= k_primary_material_slot_count)
            return primary_mesh_validation_error::material_slot_overflow;
        if (!pinned_slots[vertex.material_slot])
            return primary_mesh_validation_error::unpinned_material_slot;
    }

    const auto validate_triangle = [&vertices](std::uint32_t a, std::uint32_t b, std::uint32_t c) noexcept {
        if (a >= vertices.size() || b >= vertices.size() || c >= vertices.size())
            return primary_mesh_validation_error::index_out_of_range;
        if (vertices[a].material_slot != vertices[b].material_slot || vertices[a].material_slot != vertices[c].material_slot)
            return primary_mesh_validation_error::mixed_triangle_materials;
        return primary_mesh_validation_error::none;
    };

    if (!indices.empty()) {
        if (indices.size() % 3 != 0)
            return primary_mesh_validation_error::non_triangle_elements;
        for (std::size_t index = 0; index < indices.size(); index += 3) {
            const primary_mesh_validation_error error = validate_triangle(indices[index], indices[index + 1], indices[index + 2]);
            if (error != primary_mesh_validation_error::none)
                return error;
        }
    } else {
        if (vertices.size() % 3 != 0)
            return primary_mesh_validation_error::non_triangle_elements;
        for (std::size_t index = 0; index < vertices.size(); index += 3) {
            const primary_mesh_validation_error error = validate_triangle(
                static_cast<std::uint32_t>(index),
                static_cast<std::uint32_t>(index + 1),
                static_cast<std::uint32_t>(index + 2));
            if (error != primary_mesh_validation_error::none)
                return error;
        }
    }

    return primary_mesh_validation_error::none;
}

struct primary_meshing_simple {
    handle_mesh_asset   mesh;
    render_asset_state  mesh_state{render_asset_state::missing};
    async_upload_ticket mesh_upload;
};
