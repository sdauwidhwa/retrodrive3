#pragma once

#include <cmath>
#include <cstdint>

#include <glm/common.hpp>
#include <glm/ext/vector_double3.hpp>

// Deterministic, allocation-free, stateless scalar noise primitives — no external noise/hash
// library exists in this codebase. Every function is a pure function of its arguments: safe to
// call independently, in any order, from concurrent background-thread-pool workers, with no
// caching required for correctness (only ever for performance). Shared by terrain_generation.cpp
// (surface/cave/ore texture) and terrain_topology.cpp (junction lattice occupancy/jitter, cylinder
// bend, the fractal topology pyramid) — previously private to terrain_generation.cpp alone.
namespace terrain_noise {

// splitmix64-style mixing over a seed plus 3 integer lattice coordinates.
constexpr auto hash_u64(std::uint64_t seed, std::int64_t x, std::int64_t y, std::int64_t z) noexcept -> std::uint64_t {
    std::uint64_t h  = seed;
    h               ^= static_cast<std::uint64_t>(x) * 0x9E3779B97F4A7C15ULL;
    h                = (h ^ (h >> 30)) * 0xBF58476D1CE4E5B9ULL;
    h               ^= static_cast<std::uint64_t>(y) * 0x94D049BB133111EBULL;
    h                = (h ^ (h >> 27)) * 0x94D049BB133111EBULL;
    h               ^= static_cast<std::uint64_t>(z) * 0xD6E8FEB86659FD93ULL;
    h               ^= h >> 31;
    return h;
}

inline auto hash_to_signed_unit(std::uint64_t h) noexcept -> double {
    constexpr double inverse_2_53 = 1.0 / 9007199254740992.0;       // 2^53
    return static_cast<double>(h >> 11) * inverse_2_53 * 2.0 - 1.0; // [-1, 1)
}

// Occupancy/jitter rolls (the junction lattice) want a plain [0,1) draw, not a signed one.
inline auto hash_to_unit_interval(std::uint64_t h) noexcept -> double {
    constexpr double inverse_2_53 = 1.0 / 9007199254740992.0; // 2^53
    return static_cast<double>(h >> 11) * inverse_2_53;       // [0, 1)
}

inline auto lattice_value(std::uint64_t seed, std::int64_t x, std::int64_t y, std::int64_t z) noexcept -> double {
    return hash_to_signed_unit(hash_u64(seed, x, y, z));
}

inline auto smootherstep(double t) noexcept -> double {
    return t * t * t * (t * (t * 6.0 - 15.0) + 10.0);
}

// Trilinear-interpolated value noise, range [-1, 1].
inline auto value_noise3(std::uint64_t seed, glm::dvec3 p) noexcept -> double {
    const std::int64_t ix = static_cast<std::int64_t>(std::floor(p.x));
    const std::int64_t iy = static_cast<std::int64_t>(std::floor(p.y));
    const std::int64_t iz = static_cast<std::int64_t>(std::floor(p.z));
    const double       u  = smootherstep(p.x - static_cast<double>(ix));
    const double       v  = smootherstep(p.y - static_cast<double>(iy));
    const double       w  = smootherstep(p.z - static_cast<double>(iz));

    const double c000 = lattice_value(seed, ix, iy, iz);
    const double c100 = lattice_value(seed, ix + 1, iy, iz);
    const double c010 = lattice_value(seed, ix, iy + 1, iz);
    const double c110 = lattice_value(seed, ix + 1, iy + 1, iz);
    const double c001 = lattice_value(seed, ix, iy, iz + 1);
    const double c101 = lattice_value(seed, ix + 1, iy, iz + 1);
    const double c011 = lattice_value(seed, ix, iy + 1, iz + 1);
    const double c111 = lattice_value(seed, ix + 1, iy + 1, iz + 1);

    const double x00 = glm::mix(c000, c100, u);
    const double x10 = glm::mix(c010, c110, u);
    const double x01 = glm::mix(c001, c101, u);
    const double x11 = glm::mix(c011, c111, u);
    const double y0  = glm::mix(x00, x10, v);
    const double y1  = glm::mix(x01, x11, v);
    return glm::mix(y0, y1, w);
}

// Normalized fractal Brownian motion, range [-1, 1].
inline auto fbm_value_noise3(std::uint64_t seed, glm::dvec3 p, int octaves) noexcept -> double {
    double amplitude{1.0}, frequency{1.0}, sum{0.0}, max_amplitude{0.0};
    for (int octave = 0; octave < octaves; ++octave) {
        sum           += value_noise3(seed + static_cast<std::uint64_t>(octave) * 0x1000193ULL, p * frequency) * amplitude;
        max_amplitude += amplitude;
        amplitude     *= 0.5;
        frequency     *= 2.0;
    }
    return max_amplitude > 0.0 ? sum / max_amplitude : 0.0;
}

} // namespace terrain_noise
