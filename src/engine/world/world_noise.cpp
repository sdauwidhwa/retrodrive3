#include "engine/world/world_noise.hpp"

#include <cmath>

namespace {

// Bit-mix hash (an avalanche finalizer in the style of MurmurHash3/"wang hash") — deterministic
// pseudo-random floats keyed by lattice coordinate + seed, no PRNG state, no external dependency.
auto hash_to_unit_float(std::int32_t x, std::int32_t y, std::int32_t z, std::uint32_t seed) noexcept -> float {
    std::uint32_t h = static_cast<std::uint32_t>(x) * 0x8da6b343u;
    h ^= static_cast<std::uint32_t>(y) * 0xd8163841u;
    h ^= static_cast<std::uint32_t>(z) * 0xcb1ab31fu;
    h ^= seed * 0x165667b1u;
    h ^= h >> 15;
    h *= 0x85ebca6bu;
    h ^= h >> 13;
    h *= 0xc2b2ae35u;
    h ^= h >> 16;
    return static_cast<float>(h) / static_cast<float>(0xFFFFFFFFu); // [0,1]
}

auto smoothstep(float t) noexcept -> float {
    return t * t * (3.0f - 2.0f * t);
}

auto lerp(float a, float b, float t) noexcept -> float {
    return a + (b - a) * t;
}

} // namespace

auto value_noise3(glm::vec3 position, std::uint32_t seed) noexcept -> float {
    const glm::vec3 floor_pos{std::floor(position.x), std::floor(position.y), std::floor(position.z)};
    const auto      x0 = static_cast<std::int32_t>(floor_pos.x);
    const auto      y0 = static_cast<std::int32_t>(floor_pos.y);
    const auto      z0 = static_cast<std::int32_t>(floor_pos.z);
    const glm::vec3 frac  = position - floor_pos;
    const glm::vec3 fade{smoothstep(frac.x), smoothstep(frac.y), smoothstep(frac.z)};

    const auto corner = [&](std::int32_t dx, std::int32_t dy, std::int32_t dz) {
        return hash_to_unit_float(x0 + dx, y0 + dy, z0 + dz, seed);
    };

    const float x00 = lerp(corner(0, 0, 0), corner(1, 0, 0), fade.x);
    const float x10 = lerp(corner(0, 1, 0), corner(1, 1, 0), fade.x);
    const float x01 = lerp(corner(0, 0, 1), corner(1, 0, 1), fade.x);
    const float x11 = lerp(corner(0, 1, 1), corner(1, 1, 1), fade.x);
    const float y0_ = lerp(x00, x10, fade.y);
    const float y1_ = lerp(x01, x11, fade.y);
    const float unit = lerp(y0_, y1_, fade.z); // [0,1]

    return unit * 2.0f - 1.0f; // remap to [-1,1]
}

auto fractal_noise3(glm::vec3 position, std::uint32_t seed, int octaves, float frequency, float amplitude) noexcept -> float {
    float sum  = 0.0f;
    float freq = frequency;
    float amp  = amplitude;
    for (int octave = 0; octave < octaves; ++octave) {
        sum  += value_noise3(position * freq, seed + static_cast<std::uint32_t>(octave) * 1013u) * amp;
        freq *= 2.0f;
        amp  *= 0.5f;
    }
    return sum;
}
