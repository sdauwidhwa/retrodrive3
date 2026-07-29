#include "engine/world/world_chunk.hpp"
#include "engine/world/world_gen.hpp"
#include "engine/world/world_noise.hpp"

#include <algorithm>

auto world_chunk::generate(world_chunk_lod new_lod, std::uint32_t seed, glm::vec3 origin) -> void {
    lod          = new_lod;
    world_origin = origin;
    // Storage resolution, not tiling — this fills the 1-sample halo too (index
    // k_world_chunk_grid_resolution itself), which is what lets world_chunk_mesh.cpp mesh each
    // chunk's last cell instead of leaving a gap at every chunk boundary. See world_chunk.hpp's
    // k_world_chunk_sample_resolution comment.
    constexpr std::uint32_t n = k_world_chunk_sample_resolution;
    const int                octaves = world_chunk_lod_octave_count(new_lod);

    for (std::uint32_t z = 0; z < n; ++z) {
        for (std::uint32_t y = 0; y < n; ++y) {
            for (std::uint32_t x = 0; x < n; ++x) {
                const glm::vec3 pos = world_position(x, y, z);

                const float raw = initial_density(pos, seed, octaves);
                world_gen_density_at(x, y, z) = raw;

                if (std::clamp(raw, 0.0f, 1.0f) >= k_world_chunk_isosurface_threshold) {
                    const float temperature_value      = temperature(pos, seed + 1);
                    const float organic_concentration = organic_substance_concentration(pos, seed + 2);
                    material_at(x, y, z)               = pick_material(temperature_value, organic_concentration);
                } else {
                    material_at(x, y, z) = terrain_material::none;
                }
            }
        }
    }
}
