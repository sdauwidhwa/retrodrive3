#pragma once

#include "engine/world/world_chunk.hpp"

#include <cstdint>

#include <glm/ext/vector_float3.hpp>

// Seeded world-gen parameter functions — see docs/main.md's Terrain section. Each is a pure
// function of world position (and, for initial_density, octave count) — meant to compose flexibly
// rather than a rigid one-function-per-output split — pick_material already combines two of them.
//
// One world seed (k_world_seed below), shared by every LOD level and every chunk — never a
// different seed per level. fractal_noise3's octave series is a strict prefix sum (each octave
// depends only on world position + seed + its own index, see world_noise.cpp), so calling
// initial_density with the SAME seed/frequency/amplitude but a smaller octave count doesn't just
// approximate the finer level's field, it evaluates an exact prefix of it — the mathematical
// property that lets a coarser LOD actually agree with the finer level(s) nested inside its
// footprint at their shared low frequencies, rather than reading as an unrelated, independently-
// generated field that merely looks similar. A per-level seed would break this: even octave 0 would
// hash differently between levels, so nothing would agree at any shared position.
inline constexpr std::uint32_t k_world_seed{1};

// How many fractal_noise3 octaves initial_density includes at each LOD — more for finer levels
// (more high-frequency detail layered on top of the same low-frequency base), see k_world_seed's
// comment for why this — not a different seed — is what actually varies per LOD.
constexpr auto world_chunk_lod_octave_count(world_chunk_lod lod) noexcept -> int {
    switch (lod) {
    case world_chunk_lod::lod0:
        return 10;
    case world_chunk_lod::lod1:
        return 7;
    case world_chunk_lod::lod2:
        return 4;
    }
    return 7;
}

// Unbounded — can go well negative (empty space) or well above 1 (deep inside solid mass). What
// world_chunk::at() clamps to [0,1] to get the actual grid-state density meshing reads. `octaves`
// should come from world_chunk_lod_octave_count so the prefix-consistency described above holds.
auto initial_density(glm::vec3 world_position, std::uint32_t seed, int octaves) noexcept -> float;

// Arbitrary unit, not real-world calibrated — only its sign/threshold in pick_material matters
// today. Colder at higher world Y (a simple altitude lapse) plus noise for local variation.
auto temperature(glm::vec3 world_position, std::uint32_t seed) noexcept -> float;

// [0,1] — how organically rich a solid point is, pure noise-driven (no positional bias).
auto organic_substance_concentration(glm::vec3 world_position, std::uint32_t seed) noexcept -> float;

// Cold enough -> ice, regardless of organic concentration; otherwise high organic concentration ->
// dirt, else stone. Only ever called for a voxel already known to be solid (see world_chunk::
// generate) — never returns terrain_material::none.
auto pick_material(float temperature_value, float organic_substance_concentration_value) noexcept -> terrain_material;
