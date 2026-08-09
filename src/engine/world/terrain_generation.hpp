#pragma once

#include "engine/world/terrain_topology.hpp"
#include "engine/world/terrain_types.hpp"

#include <cstdint>

#include <glm/ext/vector_double3.hpp>

// Two pure, deterministic, seed-driven entry points sharing one topology signal (see
// terrain_topology.hpp) — no heightmap, no lod/cell-size input. classify_macro_material is
// topology-only (the cheap guess: a real separate code path, not downsampled precise data) and is
// used for every LOD level except the leaf; classify_detail_material adds the existing
// cave/surface-band/ore fbm texture on top and is used only at the leaf (level 0) — the only level
// that's edited, collided against, or needs that finer texture. This split is what keeps every
// level mutually coherent with no per-level bookkeeping while still making every coarser tier
// genuinely cheaper, not just coarser.
namespace terrain_generation {

struct terrain_generation_params {
    std::uint64_t                   seed{0};
    terrain_topology::topology_params topology{};
    double                           cave_noise_frequency{0.06};
    double                           cave_noise_threshold{0.55};
    double                           ore_noise_frequency{0.11};
    double                           ore_noise_threshold{0.82};
    double                           surface_band_thickness{2.5};

    // Fully seed-derived — nothing else needs to round-trip through persistence.
    static auto from_seed(std::uint64_t seed) -> terrain_generation_params;
};

// Topology-only, zero fbm noise calls — the cheap guess classify_detail_material below builds on.
auto classify_macro_material(const terrain_topology::topology_sample& topology) noexcept -> terrain_material;

// Topology plus the existing fbm cave/surface-band/ore texture.
auto classify_detail_material(const terrain_generation_params& params, const terrain_topology::topology_sample& topology,
                              glm::dvec3 world_position) noexcept -> terrain_material;

} // namespace terrain_generation
