#pragma once

#include "engine/graphics/render_common.hpp"

#include <filesystem>

#include <glm/ext/vector_float4.hpp>

class renderer;
class cpu_mesh;

// Thin conversion/upload layer between CPU-side asset representations and the GPU handles
// renderer's blocking upload calls hand back. Kept separate from renderer itself (which only
// deals in already-laid-out vertex buffers/texture bytes, never where they came from) and from
// gameplay code (which shouldn't need to know pipeline_primary's concrete vertex layout, or repeat
// the same "1x1 solid pixel" boilerplate every time it wants a flat-colored placeholder material).
// No caching yet — nothing today uploads the same asset twice — but every upload already funnels
// through here, so adding one later (e.g. keyed by source path) won't need to change any call site.
class graphics_asset_manager {
public:
    explicit graphics_asset_manager(renderer& engine) noexcept
        : m_p_engine(&engine) {}

    // Converts cpu_mesh's pipeline-agnostic channels into pipeline_primary's concrete vertex
    // layout and uploads it.
    auto upload_mesh(const cpu_mesh& mesh) -> handle_mesh_asset;

    // 1x1-pixel, flat-colored material with no textures — the common placeholder case (a surface
    // with a single base color, tinted only by these PBR factors, no actual texture data).
    auto upload_solid_material(glm::vec4 base_color, float metallic_factor, float roughness_factor) -> handle_primary_pbr_material;

    // Loads a real photo as the base color and procedurally derives a tangent-space normal map
    // from its own luminance (see generate_normal_map_from_albedo) — for source photos that ship
    // with no dedicated normal/metallic-roughness maps at all. Metallic-roughness stays a flat 1x1
    // texture, scaled by the given factors, same as upload_solid_material.
    auto upload_photo_material(const std::filesystem::path& albedo_path, float metallic_factor, float roughness_factor,
                               float normal_strength = 6.0f) -> handle_primary_pbr_material;

private:
    renderer* m_p_engine;
};
