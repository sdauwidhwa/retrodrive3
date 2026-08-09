#include "engine/graphics/graphics_asset_manager.hpp"
#include "engine/graphics/cpu/image.hpp"
#include "engine/graphics/cpu/mesh.hpp"
#include "engine/graphics/cpu/procedural_normal_map.hpp"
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

namespace {

auto as_texture_desc(const cpu_image& image) noexcept -> texture_rgba8_desc {
    const std::span<const std::uint8_t> pixels = image.pixels();
    return {
        .width  = static_cast<std::uint32_t>(image.width()),
        .height = static_cast<std::uint32_t>(image.height()),
        .pixels = {reinterpret_cast<const std::byte*>(pixels.data()), pixels.size()},
    };
}

auto as_texture_descs(const std::vector<cpu_image>& mip_chain) -> std::vector<texture_rgba8_desc> {
    std::vector<texture_rgba8_desc> descs;
    descs.reserve(mip_chain.size());
    for (const cpu_image& level : mip_chain)
        descs.push_back(as_texture_desc(level));
    return descs;
}

} // namespace

auto graphics_asset_manager::upload_solid_material(glm::vec4 base_color, float metallic_factor, float roughness_factor)
    -> handle_primary_pbr_material {
    constexpr std::array<std::byte, 4> k_white_pixel{std::byte{255}, std::byte{255}, std::byte{255}, std::byte{255}};
    constexpr std::array<std::byte, 4> k_flat_normal_pixel{std::byte{128}, std::byte{128}, std::byte{255}, std::byte{255}};

    const std::array<texture_rgba8_desc, 1> base_color_mip{texture_rgba8_desc{.width = 1, .height = 1, .pixels = k_white_pixel}};
    const std::array<texture_rgba8_desc, 1> normal_mip{texture_rgba8_desc{.width = 1, .height = 1, .pixels = k_flat_normal_pixel}};
    const std::array<texture_rgba8_desc, 1> metallic_roughness_mip{texture_rgba8_desc{.width = 1, .height = 1, .pixels = k_white_pixel}};

    return m_p_engine->upload_primary_material_blocking(
        base_color_mip, normal_mip, metallic_roughness_mip,
        {.base_color_factor = base_color, .metallic_factor = metallic_factor, .roughness_factor = roughness_factor});
}

auto graphics_asset_manager::upload_photo_material(const std::filesystem::path& albedo_path, float metallic_factor,
                                                    float roughness_factor, float normal_strength) -> handle_primary_pbr_material {
    constexpr std::array<std::byte, 4> k_white_pixel{std::byte{255}, std::byte{255}, std::byte{255}, std::byte{255}};

    // Full CPU-side mip chains for both albedo and normal — every level's normal map is derived
    // fresh from that level's own already-downsampled albedo (a new Sobel pass per level), not by
    // shrinking one full-resolution normal map: the latter would average four unit-vector texels
    // together without renormalizing, silently shortening (and thus de-weighting, once the shader
    // renormalizes) the result — generating each level from its own correctly-box-filtered albedo
    // sidesteps that class of bug entirely rather than needing to fix it after the fact.
    const cpu_image              albedo      = cpu_image::load(albedo_path, 4);
    const std::vector<cpu_image> albedo_mips = albedo.generate_mip_chain();

    std::vector<cpu_image> normal_mips;
    normal_mips.reserve(albedo_mips.size());
    for (const cpu_image& albedo_level : albedo_mips)
        normal_mips.push_back(generate_normal_map_from_albedo(albedo_level, normal_strength));

    // Both mip-chain vectors stay alive for the rest of this call — upload_primary_material_blocking
    // copies every level's bytes synchronously before returning, so spans borrowing into them are
    // safe here.
    const std::vector<texture_rgba8_desc>   base_color_descs = as_texture_descs(albedo_mips);
    const std::vector<texture_rgba8_desc>   normal_descs     = as_texture_descs(normal_mips);
    const std::array<texture_rgba8_desc, 1> metallic_roughness_mip{texture_rgba8_desc{.width = 1, .height = 1, .pixels = k_white_pixel}};

    return m_p_engine->upload_primary_material_blocking(
        base_color_descs, normal_descs, metallic_roughness_mip,
        {.base_color_factor = {1.0f, 1.0f, 1.0f, 1.0f}, .metallic_factor = metallic_factor, .roughness_factor = roughness_factor});
}
