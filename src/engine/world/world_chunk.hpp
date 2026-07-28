#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

// Day-1 world data: a single fixed-size cubic density volume. No multi-chunk streaming, no mesh
// extraction, no world generation yet — see docs/main.md's "Gameplay World" section for where this
// is eventually headed; this is deliberately just the data structure and a way to populate one for
// a freshly created save. See world_chunk_io.hpp for how it's actually saved/loaded — world_chunk
// itself has no notion of paths or files, only density.
inline constexpr std::uint32_t k_world_chunk_size{64};

// World units per voxel — chunk-local grid coordinates map to world space via this scale, with
// the chunk's own origin at world-space origin. 1.0 (identity) for now: nothing yet needs a chunk
// to occupy anything other than exactly k_world_chunk_size world units per axis. The one spot to
// change if that scale is ever tuned, rather than an assumption baked into meshing code.
inline constexpr float k_world_chunk_voxel_size{1.0f};

constexpr auto world_chunk_index(std::uint32_t x, std::uint32_t y, std::uint32_t z) noexcept -> std::size_t {
    // X fastest-varying, then Y, then Z. Never observed outside world_chunk itself — everything,
    // including the raw on-disk dump in world_chunk_io.cpp, goes through this same convention, so
    // the specific choice doesn't matter for correctness, only for having exactly one.
    return (static_cast<std::size_t>(z) * k_world_chunk_size + y) * k_world_chunk_size + x;
}

struct world_chunk {
    // std::vector, not an inline std::array — k_world_chunk_size^3 floats is 1 MiB, and world_chunk
    // lives inside game_state, which is stack-held; an inline array that size would bloat every
    // stack frame and any accidental by-value copy.
    std::vector<float> density = std::vector<float>(static_cast<std::size_t>(k_world_chunk_size) * k_world_chunk_size * k_world_chunk_size, 0.0f);

    auto at(std::uint32_t x, std::uint32_t y, std::uint32_t z) const noexcept -> float {
        return density[world_chunk_index(x, y, z)];
    }

    auto at(std::uint32_t x, std::uint32_t y, std::uint32_t z) noexcept -> float& {
        return density[world_chunk_index(x, y, z)];
    }

    // Deterministic content for a freshly created save — an off-center sphere (every coordinate of
    // the center deliberately different from the others and from size/2) rather than anything
    // symmetric: a save/load round-trip bug (e.g. a transposed axis) would still look identical for
    // a centered/symmetric pattern, but visibly wrong here.
    auto fill_default() noexcept -> void {
        constexpr float center_x{16.0f};
        constexpr float center_y{40.0f};
        constexpr float center_z{24.0f};
        constexpr float radius{18.0f};

        for (std::uint32_t z = 0; z < k_world_chunk_size; ++z) {
            for (std::uint32_t y = 0; y < k_world_chunk_size; ++y) {
                for (std::uint32_t x = 0; x < k_world_chunk_size; ++x) {
                    const float dx       = static_cast<float>(x) - center_x;
                    const float dy       = static_cast<float>(y) - center_y;
                    const float dz       = static_cast<float>(z) - center_z;
                    const float distance = std::sqrt(dx * dx + dy * dy + dz * dz);
                    at(x, y, z)          = radius - distance;
                }
            }
        }
    }
};
