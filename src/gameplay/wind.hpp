#pragma once

#include "gameplay/terrain.hpp"
#include <glm/ext/vector_float3.hpp>

// The wind's velocity at a position, in m/s (docs/simulation.md#wind): steady, along the ground,
// following from the seed and the unedited terrain. Zero without gravity or air.
[[nodiscard]] auto wind_at(uint64_t seed, glm::dvec3 position, const terrain_system::environment_reading& air) -> glm::vec3;
