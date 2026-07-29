#pragma once

#include "engine/world/world_chunk.hpp"

#include <cstdint>

#include <glm/ext/vector_float3.hpp>

// Seeded world-gen parameter functions — see docs/main.md's Terrain section. Each is a pure
// function of world position; "a different seed per refinement level" (world_chunk::generate)
// just means calling these with a different seed constant, not different functions. Meant to
// compose flexibly rather than a rigid one-function-per-output split — pick_material already
// combines two of them.

// Unbounded — can go well negative (empty space) or well above 1 (deep inside solid mass). What
// world_chunk::at() clamps to [0,1] to get the actual grid-state density meshing reads.
auto initial_density(glm::vec3 world_position, std::uint32_t seed) noexcept -> float;

// Arbitrary unit, not real-world calibrated — only its sign/threshold in pick_material matters
// today. Colder at higher world Y (a simple altitude lapse) plus noise for local variation.
auto temperature(glm::vec3 world_position, std::uint32_t seed) noexcept -> float;

// [0,1] — how organically rich a solid point is, pure noise-driven (no positional bias).
auto organic_substance_concentration(glm::vec3 world_position, std::uint32_t seed) noexcept -> float;

// Cold enough -> ice, regardless of organic concentration; otherwise high organic concentration ->
// dirt, else stone. Only ever called for a voxel already known to be solid (see world_chunk::
// generate) — never returns terrain_material::none.
auto pick_material(float temperature_value, float organic_substance_concentration_value) noexcept -> terrain_material;
