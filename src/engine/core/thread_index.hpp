#pragma once

#include <atomic>
#include <cstdint>

// A small sequential id, assigned once per thread the first time it's touched by either the perf
// or the log system — the one thing those two otherwise-separate components deliberately share,
// so a trace JSON's "tid" and a log file's thread_<n>.log name refer to the same physical thread.
// Backed by a single atomic fetch-add rather than std::this_thread::get_id() specifically to avoid
// needing <fmt/std.h> to format a std::thread::id, and because a small dense integer makes a nicer
// filename/JSON field than an opaque platform id.
inline auto this_thread_index() noexcept -> std::uint32_t {
    static std::atomic<std::uint32_t> s_next_index{0};
    thread_local const std::uint32_t  s_index = s_next_index.fetch_add(1, std::memory_order_relaxed);
    return s_index;
}
