#include "engine/perf/zone_ring.hpp"
#include "engine/core/thread_index.hpp"

#include <fmt/format.h>

#include <fstream>

namespace {

std::filesystem::path g_perf_dump_directory{"perf"};

auto zone_kind_name(zone_kind kind) -> const char* {
    return kind == zone_kind::gpu ? "gpu" : "cpu";
}

} // namespace

auto set_perf_dump_directory(std::filesystem::path directory) noexcept -> void {
    g_perf_dump_directory = std::move(directory);
}

auto zone_ring::dump_to_json(const std::filesystem::path& path) const noexcept -> void {
    try {
        if (path.has_parent_path()) {
            std::error_code error_code;
            std::filesystem::create_directories(path.parent_path(), error_code);
        }

        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        if (!file)
            return;

        const std::uint64_t live_count = m_cursor < k_capacity ? m_cursor : k_capacity;
        const std::uint32_t tid        = this_thread_index();

        file << "{\"traceEvents\":[";
        for (std::uint64_t i = 0; i < live_count; ++i) {
            // Oldest-to-newest order: once the ring has wrapped, the oldest still-live entry sits
            // right after the write cursor's current slot (everything before that was already
            // overwritten by a newer push).
            const std::uint64_t index = (m_cursor - live_count + i) & k_mask;
            const zone_event&   event = m_v_events[index];
            const auto          start_us =
                std::chrono::duration_cast<std::chrono::microseconds>(event.start.time_since_epoch()).count();
            const auto duration_us = std::chrono::duration_cast<std::chrono::microseconds>(event.end - event.start).count();

            if (i != 0)
                file << ',';
            file << fmt::format(
                R"({{"name":"{}","cat":"{}","ph":"X","ts":{},"dur":{},"pid":0,"tid":{}}})",
                event.name ? event.name : "",
                zone_kind_name(event.kind),
                start_us,
                duration_us,
                tid);
        }
        file << "]}";
    } catch (...) {
        // Never let a dump failure become a new failure — this is diagnostic-only output, and
        // "not fail-safe" cuts both ways: losing this dump is acceptable, crashing over it isn't.
    }
}

auto zone_ring::dump_to_json() const noexcept -> void {
    dump_to_json(g_perf_dump_directory / fmt::format("perf_thread_{}.json", this_thread_index()));
}
