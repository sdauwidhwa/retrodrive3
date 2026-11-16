#pragma once

#include "perf/capture.hpp"

// Scoped marker, with source_location captured at the marking call site. No unwinding or symbol
// resolution. Disabled capture retains only the active marked stack so a later global start can
// include already-running scopes. A thread-local buffer lock lets start/stop safely snapshot it.
class perf_zone_cpu {
public:
    explicit perf_zone_cpu(const char*          name       = nullptr,
                           std::source_location location   = std::source_location::current(),
                           zone_attributes      attributes = {},
                           zone_kind            kind       = zone_kind::cpu) noexcept
        : m_token(perf_detail::begin_scope(name ? name : location.function_name(), location, attributes, kind)) {}
    ~perf_zone_cpu() { perf_detail::end_scope(m_token); }
    perf_zone_cpu(const perf_zone_cpu&)                    = delete;
    auto operator=(const perf_zone_cpu&) -> perf_zone_cpu& = delete;

private:
    perf_detail::scope_token m_token;
};
