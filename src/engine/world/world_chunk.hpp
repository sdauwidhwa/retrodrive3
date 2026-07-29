#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

#include <glm/ext/vector_float3.hpp>

// LOD0 is the most detailed. Voxel size multiplies by 8 per coarser step; grid resolution (see
// k_world_chunk_grid_resolution below) is the SAME at every level — a coarser level therefore
// covers a physically bigger extent with the same sample count (clipmap/cascade-style LOD), not
// the same extent sampled more sparsely. See docs/main.md's Terrain section.
enum class world_chunk_lod : std::uint8_t { lod0, lod1, lod2 };

constexpr auto world_chunk_lod_voxel_size(world_chunk_lod lod) noexcept -> float {
    switch (lod) {
    case world_chunk_lod::lod0:
        return 0.125f;
    case world_chunk_lod::lod1:
        return 1.0f;
    case world_chunk_lod::lod2:
        return 8.0f;
    }
    return 1.0f;
}

// Shared grid resolution at every LOD level — was k_world_chunk_size before LOD existed, when
// there was only ever one resolution to have. A chunk's own grid origin is always world-space
// origin, at every LOD (see world_chunk::world_position). This is the *tiling* resolution — it's
// what world_chunk_lod_extent uses, so it alone determines chunk footprints/positions. Storage
// uses one more sample than this (see k_world_chunk_sample_resolution below); don't use this
// constant for array sizing/indexing, or the extra halo sample silently goes missing again.
inline constexpr std::uint32_t k_world_chunk_grid_resolution{64};

// Storage resolution: one sample wider per axis than the tiling resolution above, purely so each
// chunk's own last cell (nearest a neighboring chunk) has the corner sample it needs to be meshed
// at all — without this, that whole cell-width strip is skipped on every chunk, on every face
// touching a neighbor (a real, visible gap, not just an unstitched seam). The halo sample at index
// k_world_chunk_grid_resolution sits at world_origin + extent, i.e. exactly the neighboring
// chunk's own origin — both chunks compute it from the identical world position (world_chunk::
// generate/sample_world_gen_density), so the two sides agree on that shared boundary's data.
inline constexpr std::uint32_t k_world_chunk_sample_resolution{k_world_chunk_grid_resolution + 1};

constexpr auto world_chunk_lod_extent(world_chunk_lod lod) noexcept -> float {
    return static_cast<float>(k_world_chunk_grid_resolution) * world_chunk_lod_voxel_size(lod);
}

// Where world_chunk::at() (a [0,1] "how solid" value) actually crosses over into "solid" — density
// can no longer cross zero now that it's clamped, so meshing (world_chunk_mesh.cpp) needs to know
// where the surface actually is.
inline constexpr float k_world_chunk_isosurface_threshold{0.5f};

// `none` only ever appears on non-solid voxels and is never read by meshing (which only looks at
// material on solid corners) — kept for clarity rather than leaving material default-constructed
// to silently look like a real one.
enum class terrain_material : std::uint8_t { none, dirt, stone, ice };

constexpr auto world_chunk_index(std::uint32_t x, std::uint32_t y, std::uint32_t z) noexcept -> std::size_t {
    // X fastest-varying, then Y, then Z. Never observed outside world_chunk itself — everything,
    // including the raw on-disk dump in world_chunk_io.cpp, goes through this same convention, so
    // the specific choice doesn't matter for correctness, only for having exactly one. Strided by
    // the *storage* resolution (k_world_chunk_sample_resolution), not the tiling one — x/y/z can
    // legally be k_world_chunk_grid_resolution itself (the halo sample).
    return (static_cast<std::size_t>(z) * k_world_chunk_sample_resolution + y) * k_world_chunk_sample_resolution + x;
}

// A single chunk's data at whichever one of the 3 LOD levels it's currently resident at (whole-
// chunk residency, never a mix — see docs/main.md's Terrain section). `world_gen_density` is the
// raw, unbounded output of the world-gen functions (engine/world/world_gen.hpp); at() derives the
// [0,1] "grid-state density" meshing actually reads by clamping on the fly, rather than storing a
// second array that could drift out of sync with it — the two are separate *concepts*, not
// necessarily separate storage.
struct world_chunk {
    world_chunk_lod                lod{world_chunk_lod::lod1};
    // This chunk's world-space corner — set by generate(). Lets multiple chunks tile: each sees
    // true world positions in its own generate() call (see world_position/sample_world_gen_density
    // below), so adjacent chunks' noise reads as one continuous field rather than the same pattern
    // repeating in every chunk. Defaults to the origin, matching single-chunk (pre-tiling) callers.
    glm::vec3                      world_origin{0.0f};
    // std::vector, not an inline std::array — k_world_chunk_sample_resolution^3 floats is ~1 MiB,
    // and world_chunk lives inside game_state, which is stack-held; an inline array that size
    // would bloat every stack frame and any accidental by-value copy. Sized to the *storage*
    // resolution (includes the halo sample), not the tiling one.
    std::vector<float>             world_gen_density = std::vector<float>(
        static_cast<std::size_t>(k_world_chunk_sample_resolution) * k_world_chunk_sample_resolution * k_world_chunk_sample_resolution, 0.0f);
    std::vector<terrain_material> material = std::vector<terrain_material>(world_gen_density.size(), terrain_material::none);

    auto voxel_size() const noexcept -> float {
        return world_chunk_lod_voxel_size(lod);
    }

    auto world_position(std::uint32_t x, std::uint32_t y, std::uint32_t z) const noexcept -> glm::vec3 {
        return world_origin + glm::vec3{static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)} * voxel_size();
    }

    auto world_gen_density_at(std::uint32_t x, std::uint32_t y, std::uint32_t z) const noexcept -> float {
        return world_gen_density[world_chunk_index(x, y, z)];
    }

    auto world_gen_density_at(std::uint32_t x, std::uint32_t y, std::uint32_t z) noexcept -> float& {
        return world_gen_density[world_chunk_index(x, y, z)];
    }

    // Clamped [0,1] grid-state density — what Surface Nets extraction actually reads.
    auto at(std::uint32_t x, std::uint32_t y, std::uint32_t z) const noexcept -> float {
        return std::clamp(world_gen_density_at(x, y, z), 0.0f, 1.0f);
    }

    auto material_at(std::uint32_t x, std::uint32_t y, std::uint32_t z) const noexcept -> terrain_material {
        return material[world_chunk_index(x, y, z)];
    }

    auto material_at(std::uint32_t x, std::uint32_t y, std::uint32_t z) noexcept -> terrain_material& {
        return material[world_chunk_index(x, y, z)];
    }

    // Trilinearly samples world_gen_density at an arbitrary world position, not necessarily
    // aligned to this chunk's own grid — how a finer level refines from a coarser one (see
    // generate() below): the finer level's positions are all close together relative to this
    // chunk's much larger voxel spacing, so this only ever samples a small corner of it. Defined
    // in world_chunk.cpp (needs world_gen.hpp's noise-adjacent helpers).
    auto sample_world_gen_density(glm::vec3 world_pos) const noexcept -> float;

    // Regenerates this chunk at `new_lod`, anchored at world-space `origin` (see world_origin
    // above — defaults to the world origin for single-chunk callers). `p_coarser` must be resident
    // at the next-coarser LOD (lod1's coarser is lod2, lod0's is lod1) *and the same origin* and is
    // required for anything but lod2 (the coarsest, generated directly from the world-gen functions
    // with no dependency) — passing the wrong LOD/origin, or null for lod0/lod1, is a programming
    // error. See world_gen.hpp for the actual world-gen functions and world_chunk_stream.cpp
    // (added alongside async streaming) for how the lod2->lod1->lod0 chain is actually driven end
    // to end.
    auto generate(world_chunk_lod new_lod, const world_chunk* p_coarser, std::uint32_t seed, glm::vec3 origin = glm::vec3{0.0f}) -> void;
};
