#pragma once

#include "core/handle_pool.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

#include <glm/ext/vector_int3_sized.hpp>

// A cell is either air or exactly one solid material — the entire per-cell payload. Ore, player
// structures, and ships are separate live game_object systems; terrain only relates to them via
// collision/excavation/explosion, never by storing anything about them here.
enum class terrain_material : std::uint8_t { air = 0,
                                             stone,
                                             dirt,
                                             sand,
                                             ore_iron,
                                             ore_copper,
                                             count };
inline constexpr std::size_t k_terrain_material_count = static_cast<std::size_t>(terrain_material::count);

// Which grid-to-mesh conversion terrain_world::submit_mesh_job hands a chunk's cells to — see
// terrain_mesher.hpp's mesh_terrain_chunk/mesh_terrain_chunk_marching_cubes for the two
// implementations. Purely a render-time choice: neither affects generation, collision (collision
// always derives from the same face-culled cube geometry regardless, since physics wants exact
// axis-aligned cell boundaries either way), or the persisted grid itself.
enum class terrain_mesher_kind : std::uint8_t { cube,
                                                marching_cubes };

// A debug visualization that overrides a mesh's *albedo only* (via the existing vertex-tint path
// primary_shading_simple_pbr_resolve.frag.hlsl already multiplies into base_color — see
// terrain_lod_debug_color) — normal/roughness/metallic keep coming from the real material
// unchanged, so lighting/shape still read correctly, just recolored by LOD level for at-a-glance
// boundary inspection.
enum class terrain_albedo_debug_mode : std::uint8_t { none,
                                                      lod_level };

// Which of the N resolutions a chunk samples the same generation field at — a plain level index,
// not an enum: 0 is the leaf (finest, gameplay-canonical: the only level that's edited, collided
// against, or gets fbm cave/surface/ore texture) and terrain_layout_params::coarsest_level() is the
// coarsest. There is no per-level algorithm difference — every level differs only in cell_size (see
// terrain_layout_params::cell_size below) and, for levels above the leaf, in refining its parent
// level's already-resolved topology depth (see terrain_chunk::depth_field).
using terrain_lod = std::int32_t;

struct terrain_chunk_coord {
    glm::i64vec3 coord{0};
    terrain_lod  lod{0};

    friend auto operator==(const terrain_chunk_coord&, const terrain_chunk_coord&) noexcept -> bool = default;
};

struct terrain_chunk_coord_hash {
    auto operator()(const terrain_chunk_coord& c) const noexcept -> std::size_t {
        std::size_t seed    = std::hash<std::int64_t>{}(c.coord.x);
        const auto  combine = [&seed](std::int64_t value) noexcept {
            // boost::hash_combine's mixing constant/shift pattern.
            seed ^= std::hash<std::int64_t>{}(value) + 0x9e3779b97f4a7c15ULL + (seed << 6) + (seed >> 2);
        };
        combine(c.coord.y);
        combine(c.coord.z);
        combine(static_cast<std::int64_t>(c.lod));
        return seed;
    }
};

struct tag_terrain_chunk {};
using handle_terrain_chunk = compact_handle<tag_terrain_chunk>;

// Runtime-tunable, not compile-time constants — freely retunable without touching any other type.
// Ratio (4) <= cells_per_chunk_axis (32) is deliberate: one parent cell always covers exactly one
// child chunk's worth of footprint (never straddles several), unlike the old 2-level system's
// ratio(128) > cells_per_chunk_axis(32) case — see mask_parent_grid_for_resident_children's comment.
struct terrain_layout_params {
    std::int32_t cells_per_chunk_axis{32};
    double       leaf_cell_size{0.25};
    std::int32_t level_ratio{4}; // uniform factor between adjacent levels, per axis
    std::int32_t level_count{8}; // number of LOD levels; level 0 = leaf .. level_count-1 = coarsest

    auto finest_level() const noexcept -> terrain_lod {
        return 0;
    }

    auto coarsest_level() const noexcept -> terrain_lod {
        return level_count - 1;
    }

    auto cell_size(terrain_lod level) const noexcept -> double {
        double size = leaf_cell_size;
        for (terrain_lod i = 0; i < level; ++i)
            size *= static_cast<double>(level_ratio);
        return size;
    }

    auto chunk_world_size(terrain_lod level) const noexcept -> double {
        return cell_size(level) * static_cast<double>(cells_per_chunk_axis);
    }
};

struct terrain_streaming_params {
    // Index 0 = leaf's own radius, index level_count-1 = coarsest's. Levels 0-3 (leaf through
    // ~2km) are the near tiers — left at their original radius so close-up detail density is
    // unaffected. Levels 4-7 (8km and up) are the coarse/horizon tiers, raised from 4 to 6 chunks
    // each to push the far view distance out (see k_camera_far_z's own comment for the resulting
    // ~786km coarsest tier) — total resident chunk count grows accordingly but stays bounded
    // (still nowhere near the old single macro tier's ~17,000 at radius 16 alone).
    std::vector<std::int32_t> radius_chunks_per_level{6, 4, 4, 4, 6, 6, 6, 6};
    std::int32_t              max_generation_jobs_per_tick{8};
    // Mesh jobs are now distance-prioritized (see terrain_world::pump_ready_chunks), so this budget
    // no longer needs to be tiny purely to keep any one tick's work bounded — a somewhat larger
    // number shortens how long a nearby, freshly-relevant remask has to wait behind other eligible
    // candidates even when the prioritization sorts it first, since the whole eligible list is
    // still capped to this many submissions per tick.
    std::int32_t              max_mesh_jobs_per_tick{24};

    // Runtime-switchable via terrain_world::set_mesher_kind/set_albedo_debug_mode (which trigger a
    // full remesh of every resident chunk on change) — defaults preserve today's look exactly.
    terrain_mesher_kind       mesher_kind{terrain_mesher_kind::cube};
    terrain_albedo_debug_mode albedo_debug_mode{terrain_albedo_debug_mode::none};
};

// index terrain_material::air (0) is left invalid — nothing ever meshes an air cell, so it never
// needs a material slot.
struct terrain_material_bindings {
    std::array<handle_primary_pbr_material, k_terrain_material_count> by_material{};
};

// Flat N^3 storage shared by both LODs (same cells_per_chunk_axis at either resolution — see
// terrain_layout_params). Deliberately just a material array: no density, no per-cell metadata.
struct terrain_chunk_grid {
    std::vector<terrain_material> cells;

    static auto flat_index(std::int32_t x, std::int32_t y, std::int32_t z, std::int32_t n) noexcept -> std::size_t {
        return static_cast<std::size_t>(x) +
               static_cast<std::size_t>(n) * (static_cast<std::size_t>(y) + static_cast<std::size_t>(n) * static_cast<std::size_t>(z));
    }

    auto at(std::int32_t x, std::int32_t y, std::int32_t z, std::int32_t n) const noexcept -> terrain_material {
        return cells[flat_index(x, y, z, n)];
    }

    auto at(std::int32_t x, std::int32_t y, std::int32_t z, std::int32_t n) noexcept -> terrain_material& {
        return cells[flat_index(x, y, z, n)];
    }
};
