#pragma once

#include "perf/context.hpp"

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <set>
#include <source_location>
#include <thread>
#include <utility>
#include <vector>

class thread_pool {
public:
    explicit thread_pool(std::size_t worker_count, std::int32_t min_priority = 0, std::int32_t max_priority = 0);
    // Default worker count (hardware_concurrency), explicit priority range -- for a caller that
    // wants prioritized scheduling (see submit's priority parameter) without picking its own
    // worker count.
    explicit thread_pool(std::int32_t min_priority, std::int32_t max_priority);
    thread_pool();
    ~thread_pool();

    thread_pool(const thread_pool&)                    = delete;
    auto operator=(const thread_pool&) -> thread_pool& = delete;
    thread_pool(thread_pool&&)                         = delete;
    auto operator=(thread_pool&&) -> thread_pool&      = delete;

    auto submit(std::function<void()> task, std::int32_t priority = 0, const char* name = "task", std::source_location location = std::source_location::current()) -> void;

    [[nodiscard]] auto worker_count() const noexcept -> std::size_t { return m_workers.size(); }
    [[nodiscard]] auto max_priority() const noexcept -> std::int32_t { return m_max_priority; }

    auto shutdown() -> void;

private:
    struct queued_task {
        std::function<void()>                 function;
        const char*                           name{};
        std::source_location                  location{};
        perf_context                          origin{};
        std::chrono::steady_clock::time_point submitted{};
        std::uint64_t                         id{};
        std::uint32_t                         submit_thread{};
        std::int32_t                          priority{};
    };
    struct task_queue_set {
        explicit task_queue_set(std::size_t priority_count)
            : queues(priority_count) {
            active_priorities.reserve(priority_count);
        }

        std::vector<std::deque<queued_task>> queues;
        std::vector<std::size_t>             active_priorities;
        std::size_t                          task_count{0};
    };

    auto worker_loop(std::stop_token stop_token, std::size_t worker_index) -> void;
    auto pop_task(std::size_t worker_index) -> queued_task;

    std::mutex                  m_mutex;
    std::mutex                  m_shutdown_mutex;
    bool                        m_accepting{true};
    std::condition_variable_any m_cv;

    std::int32_t                                  m_min_priority;
    std::int32_t                                  m_max_priority;
    std::size_t                                   m_external_source;
    std::vector<task_queue_set>                   m_queue_sets;
    std::set<std::pair<std::size_t, std::size_t>> m_ready_sources;
    std::vector<std::jthread>                     m_workers;
};
