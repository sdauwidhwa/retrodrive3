#pragma once

#include "engine/perf/zone_event.hpp"
#include "engine/perf/zone_ring.hpp"

#include <chrono>

// RAII CPU zone marker: declare one at the top of whatever scope you want timed —
// `perf_zone_cpu zone("gameplay_tick");` — same "avoid a single-use helper, use a commented scoped
// block instead" shape docs/styles.md already prescribes, just also timed. Deliberately not built
// on utils/defer.hpp: that type wraps a std::function for one-off cleanup, the wrong tool for a
// hot path called many times per frame — this stores just a name pointer and a timestamp, with
// zero heap allocation.
class perf_zone_cpu {
public:
    explicit perf_zone_cpu(const char* name) noexcept
        : m_name(name)
        , m_start(std::chrono::steady_clock::now())
        , m_depth(zone_ring::instance().enter_depth()) {}

    perf_zone_cpu(const perf_zone_cpu&)                    = delete;
    auto operator=(const perf_zone_cpu&) -> perf_zone_cpu& = delete;

    ~perf_zone_cpu() {
        const auto end = std::chrono::steady_clock::now();
        zone_ring::instance().exit_depth();
        zone_ring::instance().push({
            .name  = m_name,
            .start = m_start,
            .end   = end,
            .depth = m_depth,
            .kind  = zone_kind::cpu,
        });
    }

private:
    const char*                           m_name;
    std::chrono::steady_clock::time_point m_start;
    std::uint16_t                         m_depth;
};
