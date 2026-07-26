#pragma once

#include "engine/perf/zone_event.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>

// Fixed-capacity, thread_local ring buffer of completed zones. Every thread that ever records a
// zone (CPU via perf_zone_cpu, GPU via gpu_timestamps) gets exactly one of these, lazily
// constructed on first use via instance(). No registry, no cross-thread pointers, no lock on the
// push path — a thread only ever touches its own buffer, and only ever dumps its own buffer,
// eliminating any torn-read/use-after-free hazard a cross-thread reader would otherwise risk.
// Deliberately not fail-safe: once the ring wraps, the oldest still-live entry is silently
// overwritten — acceptable data loss for a profiler, never acceptable for the log system, which
// is why the two components don't share this type.
class zone_ring {
public:
    static constexpr std::size_t k_capacity = 65536; // power of two: index via mask, no modulo
    static constexpr std::size_t k_mask     = k_capacity - 1;

    static auto instance() noexcept -> zone_ring& {
        thread_local zone_ring s_ring;
        return s_ring;
    }

    auto push(zone_event event) noexcept -> void {
        m_v_events[m_cursor & k_mask] = event;
        ++m_cursor;
    }

    // perf_zone_cpu (and gpu_timestamps, for GPU zones) call these to track nesting depth —
    // per-instance rather than a separate thread_local, since this object is already one-per-
    // thread itself.
    auto enter_depth() noexcept -> std::uint16_t {
        return m_depth++;
    }

    auto exit_depth() noexcept -> void {
        --m_depth;
    }

    // Serializes this thread's own currently-live events as Chrome Trace Event Format ("ph":"X"
    // duration events — the natural fit for a batch dump of already-completed zones, unlike
    // streaming "B"/"E" pairs which would need matching logic on the reading side). Safe to call
    // multiple times (e.g. explicitly mid-run, and again automatically at thread exit via the
    // destructor) — each call just re-dumps whatever's currently live. Never throws; a failed
    // dump (bad path, disk full, ...) is silently dropped, matching "not fail-safe."
    auto dump_to_json(const std::filesystem::path& path) const noexcept -> void;

    // Convenience overload: dumps to {perf dump directory}/perf_thread_{this_thread_index()}.json
    // (see set_perf_dump_directory below).
    auto dump_to_json() const noexcept -> void;

    ~zone_ring() {
        dump_to_json();
    }

private:
    zone_ring() = default;

    std::array<zone_event, k_capacity> m_v_events{};
    std::uint64_t                      m_cursor{0};
    std::uint16_t                      m_depth{0};
};

// Sets the directory zone_ring's parameterless dump_to_json()/its own destructor write into.
// Intended to be called once, from the main thread, during single-threaded startup before any
// other thread could plausibly start recording zones — matches this codebase's existing
// once-during-startup singleton-configuration pattern (e.g. device_context::initialize()), so no
// synchronization guards this beyond "call it before anything else touches perf." If never
// called, defaults to a "perf" directory under the current working directory.
auto set_perf_dump_directory(std::filesystem::path directory) noexcept -> void;
