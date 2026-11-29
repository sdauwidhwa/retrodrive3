#pragma once

#include "perf/zone_event.hpp"

#include <cstddef>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

struct perf_capture_options {
    std::size_t max_events_per_thread{16384};
};

struct perf_capture_result {
    bool                  was_running{};
    bool                  success{};
    std::uint64_t         capture_id{};
    std::uint64_t         event_count{};
    std::uint64_t         dropped_events{};
    std::filesystem::path trace_path;
    std::filesystem::path table_path;
    std::filesystem::path thread_table_path;
};

// Immutable stopped-capture data for native inspection. Event indices still match parent_event
// ids. Marker names/source strings retain their required static lifetime.
struct perf_capture_snapshot {
    struct thread {
        std::uint32_t           id{};
        std::string             name;
        std::uint64_t           dropped_events{};
        std::vector<zone_event> events;
    };
    std::uint64_t                         capture_id{};
    std::chrono::steady_clock::time_point start;
    std::chrono::steady_clock::time_point end;
    std::uint64_t                         event_count{};
    std::uint64_t                         dropped_events{};
    bool                                  reports_written{};
    std::vector<thread>                   threads;
};

auto latest_perf_capture_snapshot() noexcept -> std::shared_ptr<const perf_capture_snapshot>;

// Process-wide, serialized controls. Starting an active session never clears it; stopping an
// inactive one is a no-op. Stop freezes all producer buffers and writes the reports before
// returning. It never waits for a task to finish. There are no automatic per-thread dumps.
auto start_perf_capture(perf_capture_options options = {}) noexcept -> bool;
auto stop_perf_capture() noexcept -> perf_capture_result;
auto stop_and_log_perf_capture() noexcept -> bool;
auto active_perf_capture_id() noexcept -> std::uint64_t;
auto set_perf_dump_directory(std::filesystem::path directory) noexcept -> void;
auto set_perf_thread_name(const char* name) noexcept -> void; // stable literal, like zone names

// Delayed GPU results must supply the session that submitted them. CPU scopes use zone_marker.
auto record_perf_event(zone_event event, std::uint64_t capture_id) noexcept -> void;

namespace perf_detail {
struct thread_capture;
struct scope_token {
    std::shared_ptr<thread_capture> thread;
    std::uint64_t                   scope_id{};
};
auto begin_scope(const char* name, std::source_location location, zone_attributes attributes, zone_kind kind) noexcept -> scope_token;
auto end_scope(const scope_token& token) noexcept -> void;
} // namespace perf_detail
