#pragma once

#include "perf/context.hpp"

#include <chrono>
#include <cstdint>
#include <source_location>

enum class zone_kind : std::uint8_t { cpu,
                                      cpu_wait,
                                      gpu,
                                      task_queue };

struct zone_attributes {
    int           lod{-1};
    std::int64_t  chunk_x{};
    std::int64_t  chunk_y{};
    std::int64_t  chunk_z{};
    std::uint64_t revision{};
    std::uint64_t task_id{};
    std::uint32_t submit_thread{};
    std::int32_t  priority{};
};

// Names and source strings have static lifetime. Parent/event ids are local to one thread's
// capture. Only manually marked scopes participate in the CPU tree; queue/GPU spans are separate.
struct zone_event {
    const char*                           name{nullptr};
    perf_clock::time_point                start{};
    perf_clock::time_point                end{};
    zone_kind                             kind{zone_kind::cpu};
    std::source_location                  location{};
    perf_context                          context{};
    zone_attributes                       attributes{};
    std::uint32_t                         parent_event{};
    std::uint32_t                         path_node{};
    bool                                  clipped_start{};
    bool                                  clipped_end{};
};
