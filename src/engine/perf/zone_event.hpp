#pragma once

#include <chrono>
#include <cstdint>

enum class zone_kind : std::uint8_t {
    cpu,
    gpu,
};

// Trivially copyable on purpose — this is what lives in zone_ring's fixed-capacity array. `name`
// must be a stable pointer (a string literal at the call site, never a formatted/owned string):
// the ring buffer never copies or frees it, only carries the pointer forward to the JSON dump.
struct zone_event {
    const char*                           name{nullptr};
    std::chrono::steady_clock::time_point start{};
    std::chrono::steady_clock::time_point end{};
    std::uint16_t                         depth{0};
    zone_kind                             kind{zone_kind::cpu};
};
