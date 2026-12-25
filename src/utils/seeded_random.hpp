#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <type_traits>

// SplitMix64's finaliser. World generation, placement, saves and the wire depend on its exact output,
// so changing it changes every world.
[[nodiscard]] constexpr auto hash_mix(uint64_t value) noexcept -> uint64_t {
    value ^= value >> 30;
    value *= 0xbf58476d1ce4e5b9ULL;
    value ^= value >> 27;
    value *= 0x94d049bb133111ebULL;
    return value ^ (value >> 31);
}

// Folds integers and enums into the start, one hash_mix each, in order. Negative values sign-extend.
// Floats are refused: -0 and NaN make their bits ambiguous.
template <class... Values>
[[nodiscard]] constexpr auto hash_values(uint64_t start, Values... values) noexcept -> uint64_t {
    static_assert(((std::is_integral_v<Values> || std::is_enum_v<Values>) && ...));
    ((start = hash_mix(start ^ static_cast<uint64_t>(values))), ...);
    return start;
}

// SplitMix64: the same state gives the same sequence on every platform.
struct seeded_random {
    uint64_t state;

    // Uniform in [0, 1).
    auto next() noexcept -> double {
        state += 0x9e3779b97f4a7c15ULL;
        return static_cast<double>(hash_mix(state) >> 11) * 0x1.0p-53;
    }
    auto pick(size_t count) noexcept -> size_t { return std::min(count - 1, static_cast<size_t>(next() * static_cast<double>(count))); }
};
