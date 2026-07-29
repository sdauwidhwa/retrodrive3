#pragma once

#include <cstdint>

#include <glm/ext/vector_float3.hpp>

// Small self-contained seeded noise primitive — no external dependency. Hash-lattice *value*
// noise (not gradient/Perlin — simpler, and plenty for this engine's current needs), smoothstep-
// faded trilinear interpolation between lattice corners, then fBm-style octave summing on top.
// First consumer: world_gen.hpp's initial_density/temperature/organic_substance_concentration.

// Returns a value in [-1, 1].
auto value_noise3(glm::vec3 position, std::uint32_t seed) noexcept -> float;

// Sum of value_noise3 at `octaves` steps of doubling frequency / halving amplitude (standard
// fractional Brownian motion) — `frequency`/`amplitude` are the first (lowest-frequency,
// largest-amplitude) octave's values. Each octave also gets its own derived seed so octaves don't
// just repeat the same lattice at a different scale.
auto fractal_noise3(glm::vec3 position, std::uint32_t seed, int octaves, float frequency, float amplitude) noexcept -> float;
