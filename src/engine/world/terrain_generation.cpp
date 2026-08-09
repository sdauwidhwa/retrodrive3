#include "engine/world/terrain_generation.hpp"
#include "engine/world/terrain_noise.hpp"

namespace terrain_generation {

auto terrain_generation_params::from_seed(std::uint64_t seed) -> terrain_generation_params {
    terrain_generation_params params;
    params.seed             = seed;
    params.topology.seed    = seed;
    params.surface_band_thickness = 1.0;
    return params;
}

auto classify_macro_material(const terrain_topology::topology_sample& topology) noexcept -> terrain_material {
    return topology.depth > 0.0 ? terrain_material::stone : terrain_material::air;
}

auto classify_detail_material(const terrain_generation_params& params, const terrain_topology::topology_sample& topology,
                              glm::dvec3 world_position) noexcept -> terrain_material {
    if (!(topology.depth > 0.0))
        return terrain_material::air;

    const double cave = terrain_noise::fbm_value_noise3(params.seed ^ 0xC5C5C5C5ULL, world_position * params.cave_noise_frequency, 4);
    if (cave > params.cave_noise_threshold)
        return terrain_material::air;

    if (topology.depth < params.surface_band_thickness) {
        const double biome = terrain_noise::fbm_value_noise3(params.seed ^ 0xB100B100ULL, world_position * 0.01, 3);
        return biome > 0.3 ? terrain_material::sand : terrain_material::dirt;
    }

    const double ore = terrain_noise::fbm_value_noise3(params.seed ^ 0x0000ADD0ULL, world_position * params.ore_noise_frequency, 3);
    if (ore > params.ore_noise_threshold) {
        const double ore_kind = terrain_noise::fbm_value_noise3(params.seed ^ 0x0000BEEFULL, world_position * 0.05, 2);
        return ore_kind > 0.0 ? terrain_material::ore_iron : terrain_material::ore_copper;
    }
    return terrain_material::stone;
}

} // namespace terrain_generation
