#pragma once

#include <chrono>
#include <cstdint>

using perf_clock = std::chrono::steady_clock;

// Execution context is independent of recording: a capture can start in the middle of a task.
enum class perf_execution_kind : std::uint8_t { other,
                                                frame,
                                                tick,
                                                async_task };

struct perf_context {
    perf_execution_kind kind{perf_execution_kind::other};
    std::uint64_t       unit_id{};
    std::uint64_t       frame_id{};
    std::uint64_t       tick_id{};
    perf_execution_kind origin_kind{perf_execution_kind::other};
    std::uint64_t       origin_unit_id{};
};

inline thread_local perf_context t_perf_context;
auto                             next_perf_unit_id() noexcept -> std::uint64_t;

class perf_execution_scope {
public:
    explicit perf_execution_scope(perf_execution_kind kind, std::uint64_t unit_id = 0, perf_context origin = {}) noexcept
        : m_previous(t_perf_context) {
        perf_context context = kind == perf_execution_kind::async_task ? origin : m_previous;
        context.kind         = kind;
        context.unit_id      = unit_id ? unit_id : next_perf_unit_id();
        if (kind == perf_execution_kind::frame) {
            context = {.kind = kind, .unit_id = context.unit_id, .frame_id = context.unit_id};
        } else if (kind == perf_execution_kind::tick) {
            context.tick_id = context.unit_id;
        } else if (kind == perf_execution_kind::async_task) {
            context.origin_kind    = origin.kind;
            context.origin_unit_id = origin.unit_id;
        }
        t_perf_context = context;
    }
    ~perf_execution_scope() { t_perf_context = m_previous; }
    perf_execution_scope(const perf_execution_scope&)                    = delete;
    auto operator=(const perf_execution_scope&) -> perf_execution_scope& = delete;

private:
    perf_context m_previous;
};
