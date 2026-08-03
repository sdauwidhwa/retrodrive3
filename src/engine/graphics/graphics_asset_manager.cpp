#include "engine/graphics/graphics_asset_manager.hpp"
#include "engine/graphics/cpu/mesh.hpp"
#include "engine/graphics/renderer.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace {

auto pack_tint(glm::vec4 color) noexcept -> std::array<std::uint8_t, 4> {
    std::array<std::uint8_t, 4> result{};
    for (std::size_t channel = 0; channel < result.size(); ++channel) {
        const float normalized = std::clamp(color[channel], 0.0f, 1.0f);
        result[channel]        = static_cast<std::uint8_t>(std::lround(normalized * 255.0f));
    }
    return result;
}

// cpu_mesh stays pipeline-agnostic (generic channels only) — this is the glue that interleaves it
// into the concrete vertex layout pipeline_primary's gbuffer pass reads. Most generators (cube,
// cylinder, sphere) never set a color channel at all, in which case every vertex tints white (a
// no-op modulation). Any imported or future procedurally generated color is packed to the
// primary layout's normalized RGBA8 tint here.
auto to_primary_vertices(const cpu_mesh& mesh) -> std::vector<primary_meshing_simple_vertex> {
    const auto positions = mesh.vertices().positions();
    const auto normals   = mesh.vertices().normals();
    const auto texcoords = mesh.vertices().texcoords0();
    const auto tangents  = mesh.vertices().tangents();

    const bool                       wz_has_color = mesh.vertices().has_channel(cpu_mesh_vert::channel::color);
    const std::span<const glm::vec4> colors       = wz_has_color ? mesh.vertices().colors() : std::span<const glm::vec4>{};

    std::vector<primary_meshing_simple_vertex> result(mesh.vertices().vertex_count());
    for (std::size_t i = 0; i < result.size(); ++i) {
        result[i] = primary_meshing_simple_vertex{
            .position   = positions[i],
            .normal     = normals[i],
            .tangent    = tangents[i],
            .texcoord   = texcoords[i],
            .tint_rgba8 = pack_tint(wz_has_color ? colors[i] : glm::vec4{1.0f, 1.0f, 1.0f, 1.0f}),
        };
    }
    return result;
}

} // namespace

auto graphics_asset_manager::upload_mesh(const cpu_mesh& mesh) -> handle_mesh_asset {
    const std::vector<primary_meshing_simple_vertex> vertices = to_primary_vertices(mesh);
    return m_p_engine->upload_primary_mesh_blocking(vertices, mesh.indices().data());
}

auto graphics_asset_manager::upload_solid_material(glm::vec4 base_color, float metallic_factor, float roughness_factor)
    -> handle_primary_pbr_material {
    constexpr std::array<std::byte, 4> k_white_pixel{std::byte{255}, std::byte{255}, std::byte{255}, std::byte{255}};
    constexpr std::array<std::byte, 4> k_flat_normal_pixel{std::byte{128}, std::byte{128}, std::byte{255}, std::byte{255}};

    return m_p_engine->upload_primary_material_blocking(
        {.width = 1, .height = 1, .pixels = k_white_pixel},
        {.width = 1, .height = 1, .pixels = k_flat_normal_pixel},
        {.width = 1, .height = 1, .pixels = k_white_pixel},
        {.base_color_factor = base_color, .metallic_factor = metallic_factor, .roughness_factor = roughness_factor});
}
