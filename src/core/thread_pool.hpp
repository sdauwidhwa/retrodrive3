#pragma once

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <set>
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

    auto submit(std::function<void()> task, std::int32_t priority = 0) -> void;

    [[nodiscard]] auto worker_count() const noexcept -> std::size_t { return m_workers.size(); }

    auto shutdown() -> void;

private:
    struct task_queue_set {
        explicit task_queue_set(std::size_t priority_count)
            : queues(priority_count) {
            active_priorities.reserve(priority_count);
        }

        std::vector<std::deque<std::function<void()>>> queues;
        std::vector<std::size_t>                       active_priorities;
        std::size_t                                    task_count{0};
    };

    auto worker_loop(std::stop_token stop_token, std::size_t worker_index) -> void;
    auto pop_task(std::size_t worker_index) -> std::function<void()>;

    std::mutex                  m_mutex;
    std::condition_variable_any m_cv;

    std::int32_t                                  m_min_priority;
    std::int32_t                                  m_max_priority;
    std::size_t                                   m_external_source;
    std::vector<task_queue_set>                   m_queue_sets;
    std::set<std::pair<std::size_t, std::size_t>> m_ready_sources;
    std::vector<std::jthread>                     m_workers;
};
