#include "engine/world/world_chunk.hpp"
#include "engine/world/world_gen.hpp"
#include "engine/world/world_noise.hpp"

#include <algorithm>
#include <utility>

auto world_chunk::sample_world_gen_density(glm::vec3 world_pos) const noexcept -> float {
    constexpr std::uint32_t n = k_world_chunk_sample_resolution;
    const glm::vec3         grid_pos = (world_pos - world_origin) / voxel_size();

    // Clamped-boundary sampling (never reads outside the grid) — same reasoning as world_chunk_
    // mesh.cpp's gradient sampling: this only ever matters right at this chunk's own edge.
    const auto axis_corners = [](float coordinate) -> std::pair<std::uint32_t, std::uint32_t> {
        const float clamped = std::clamp(coordinate, 0.0f, static_cast<float>(n - 1));
        const auto  i0       = static_cast<std::uint32_t>(clamped);
        const auto  i1       = std::min(i0 + 1u, n - 1u);
        return {i0, i1};
    };
    const auto [x0, x1] = axis_corners(grid_pos.x);
    const auto [y0, y1] = axis_corners(grid_pos.y);
    const auto [z0, z1] = axis_corners(grid_pos.z);

    const glm::vec3 frac{
        std::clamp(grid_pos.x, 0.0f, static_cast<float>(n - 1)) - static_cast<float>(x0),
        std::clamp(grid_pos.y, 0.0f, static_cast<float>(n - 1)) - static_cast<float>(y0),
        std::clamp(grid_pos.z, 0.0f, static_cast<float>(n - 1)) - static_cast<float>(z0),
    };

    const auto lerp   = [](float a, float b, float t) { return a + (b - a) * t; };
    const auto sample = [this](std::uint32_t x, std::uint32_t y, std::uint32_t z) { return world_gen_density_at(x, y, z); };

    const float x00 = lerp(sample(x0, y0, z0), sample(x1, y0, z0), frac.x);
    const float x10 = lerp(sample(x0, y1, z0), sample(x1, y1, z0), frac.x);
    const float x01 = lerp(sample(x0, y0, z1), sample(x1, y0, z1), frac.x);
    const float x11 = lerp(sample(x0, y1, z1), sample(x1, y1, z1), frac.x);
    const float y0_ = lerp(x00, x10, frac.y);
    const float y1_ = lerp(x01, x11, frac.y);
    return lerp(y0_, y1_, frac.z);
}

auto world_chunk::generate(world_chunk_lod new_lod, const world_chunk* p_coarser, std::uint32_t seed, glm::vec3 origin) -> void {
    lod          = new_lod;
    world_origin = origin;
    // Storage resolution, not tiling — this fills the 1-sample halo too (index
    // k_world_chunk_grid_resolution itself), which is what lets world_chunk_mesh.cpp mesh each
    // chunk's last cell instead of leaving a gap at every chunk boundary. See world_chunk.hpp's
    // k_world_chunk_sample_resolution comment.
    constexpr std::uint32_t n = k_world_chunk_sample_resolution;

    // Coarse-to-fine refinement: a finer level samples its coarser prerequisite's raw world-gen
    // density as a base, then adds one more noise octave at this level's own seed — never
    // regenerated from initial_density directly except at lod2, the coarsest/first-generated
    // level. See world_chunk.hpp's generate() comment for why p_coarser is required below lod2.
    for (std::uint32_t z = 0; z < n; ++z) {
        for (std::uint32_t y = 0; y < n; ++y) {
            for (std::uint32_t x = 0; x < n; ++x) {
                const glm::vec3 pos = world_position(x, y, z);

                float raw;
                if (p_coarser) {
                    const float base  = p_coarser->sample_world_gen_density(pos);
                    const float extra = fractal_noise3(pos, seed, 3, 0.3f, 0.4f);
                    raw               = base + extra;
                } else {
                    raw = initial_density(pos, seed);
                }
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
