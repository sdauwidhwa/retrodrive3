#include "engine/world/world_gen.hpp"
#include "engine/world/world_noise.hpp"

#include <algorithm>

auto initial_density(glm::vec3 world_position, std::uint32_t seed, int octaves) noexcept -> float {
    // Pure noise, no localized shape (e.g. the earlier fixed test sphere) — density is now real
    // terrain everywhere in space, not just near one fixed point, which is what actually makes
    // tiling multiple chunks (game_state::terrain_slots) worth looking at. Base frequency/amplitude
    // are fixed regardless of `octaves` — see world_chunk_lod_octave_count's comment for why only
    // the octave count is meant to vary per LOD.
    return fractal_noise3(world_position, seed, octaves, 0.15f, 6.0f);
}

auto temperature(glm::vec3 world_position, std::uint32_t seed) noexcept -> float {
    constexpr float k_reference_temperature{20.0f};
    constexpr float k_lapse_rate{0.3f}; // per world unit of Y
    const float      base      = k_reference_temperature - k_lapse_rate * world_position.y;
    const float      variation = fractal_noise3(world_position, seed, 3, 0.05f, 4.0f);
    return base + variation;
}

auto organic_substance_concentration(glm::vec3 world_position, std::uint32_t seed) noexcept -> float {
    const float raw = fractal_noise3(world_position, seed, 3, 0.08f, 1.0f);
    return std::clamp(raw * 0.5f + 0.5f, 0.0f, 1.0f);
}

auto pick_material(float temperature_value, float organic_substance_concentration_value) noexcept -> terrain_material {
    constexpr float k_ice_threshold{0.0f};
    constexpr float k_dirt_threshold{0.55f};

    if (temperature_value < k_ice_threshold)
        return terrain_material::ice;
    if (organic_substance_concentration_value > k_dirt_threshold)
        return terrain_material::dirt;
    return terrain_material::stone;
}
