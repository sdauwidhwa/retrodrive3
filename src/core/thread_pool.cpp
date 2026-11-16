#include "core/thread_pool.hpp"
#include "core/thread_index.hpp"
#include "perf/zone_marker.hpp"

#include <algorithm>
#include <stdexcept>

namespace {
thread_local thread_pool* t_thread_pool{nullptr};
thread_local std::size_t  t_worker_index{0};

auto priority_count(std::int32_t min_priority, std::int32_t max_priority) -> std::size_t {
    if (min_priority > max_priority)
        throw std::invalid_argument("thread_pool minimum priority exceeds maximum priority");
    return static_cast<std::size_t>(static_cast<std::int64_t>(max_priority) - min_priority + 1);
}
} // namespace

auto thread_pool::pop_task(std::size_t worker_index) -> queued_task {
    const auto highest_ready = *m_ready_sources.rbegin();
    auto&      local         = m_queue_sets[worker_index];

    std::size_t source_index = highest_ready.second;
    if (!local.active_priorities.empty() && local.active_priorities.front() == highest_ready.first)
        source_index = worker_index;

    auto&             source         = m_queue_sets[source_index];
    const std::size_t priority_index = source.active_priorities.front();
    auto&             queue          = source.queues[priority_index];

    queued_task task;
    if (source_index == worker_index) {
        task = std::move(queue.back());
        queue.pop_back();
    } else {
        task = std::move(queue.front());
        queue.pop_front();
    }
    --source.task_count;

    if (queue.empty()) {
        m_ready_sources.erase({priority_index, source_index});
        std::pop_heap(source.active_priorities.begin(), source.active_priorities.end());
        source.active_priorities.pop_back();
        if (!source.active_priorities.empty())
            m_ready_sources.emplace(source.active_priorities.front(), source_index);
    }
    return task;
}

auto thread_pool::worker_loop(std::stop_token stop_token, std::size_t worker_index) -> void {
    t_thread_pool  = this;
    t_worker_index = worker_index;
    set_perf_thread_name("worker");

    while (true) {
        queued_task task;
        {
            std::unique_lock lock(m_mutex);
            m_cv.wait(lock, stop_token, [this] { return !m_ready_sources.empty(); });
            if (stop_token.stop_requested()) {
                t_thread_pool = nullptr;
                return;
            }
            task = pop_task(worker_index);
        }
        perf_execution_scope  execution(perf_execution_kind::async_task, task.id, task.origin);
        const zone_attributes attributes{.task_id = task.id, .submit_thread = task.submit_thread, .priority = task.priority};
        const auto            started = std::chrono::steady_clock::now();
        record_perf_event({.name = task.name, .start = task.submitted, .end = started, .kind = zone_kind::task_queue, .location = task.location, .context = t_perf_context, .attributes = attributes}, active_perf_capture_id());
        perf_zone_cpu task_zone(task.name, task.location, attributes);
        task.function();
    }
}


thread_pool::thread_pool(std::size_t worker_count, std::int32_t min_priority, std::int32_t max_priority)
    : m_min_priority(min_priority)
    , m_max_priority(max_priority)
    , m_external_source(worker_count) {
    const std::size_t priorities = priority_count(min_priority, max_priority);
    m_queue_sets.reserve(worker_count + 1);
    for (std::size_t i = 0; i <= worker_count; ++i)
        m_queue_sets.emplace_back(priorities);

    m_workers.reserve(worker_count);
    for (std::size_t i = 0; i < worker_count; ++i)
        m_workers.emplace_back([this, i](std::stop_token stop_token) { worker_loop(stop_token, i); });
}

thread_pool::thread_pool(std::int32_t min_priority, std::int32_t max_priority)
    : thread_pool(std::max<std::size_t>(1, std::thread::hardware_concurrency()), min_priority, max_priority) {}

thread_pool::thread_pool()
    : thread_pool(std::max<std::size_t>(1, std::thread::hardware_concurrency()), 0, 0) {}

thread_pool::~thread_pool() {
    shutdown();
}

auto thread_pool::shutdown() -> void {
    std::scoped_lock            shutdown_lock(m_shutdown_mutex);
    std::vector<task_queue_set> discarded;
    {
        std::scoped_lock lock(m_mutex);
        m_accepting = false;
        discarded.swap(m_queue_sets);
        m_ready_sources.clear();
    }
    for (std::jthread& worker : m_workers)
        worker.request_stop();
    // Drop callback captures outside the queue lock (task-group tickets notify their owners).
    discarded.clear();
    m_cv.notify_all();
    for (std::jthread& worker : m_workers) {
        if (worker.joinable())
            worker.join();
    }
}

auto thread_pool::submit(std::function<void()> task, std::int32_t priority, const char* name, std::source_location location) -> void {
    queued_task work{.function = std::move(task), .name = name ? name : "task", .location = location, .origin = t_perf_context, .submitted = std::chrono::steady_clock::now(), .id = next_perf_unit_id(), .submit_thread = this_thread_index(), .priority = priority};
    bool        notify_worker{true};
    {
        std::lock_guard lock(m_mutex);
        if (!m_accepting)
            throw std::logic_error("thread_pool no longer accepts tasks");
        if (priority < m_min_priority || priority > m_max_priority)
            throw std::out_of_range("thread_pool task priority is outside the configured range");

        const std::size_t priority_index   = static_cast<std::size_t>(static_cast<std::int64_t>(priority) - m_min_priority);
        const std::size_t source_index     = t_thread_pool == this ? t_worker_index : m_external_source;
        auto&             source           = m_queue_sets[source_index];
        auto&             queue            = source.queues[priority_index];
        const bool        was_empty        = queue.empty();
        const bool        source_was_empty = source.active_priorities.empty();
        const std::size_t old_top          = source_was_empty ? 0 : source.active_priorities.front();

        queue.push_back(std::move(work));
        ++source.task_count;
        if (was_empty) {
            source.active_priorities.push_back(priority_index);
            std::push_heap(source.active_priorities.begin(), source.active_priorities.end());
            if (source_was_empty) {
                m_ready_sources.emplace(priority_index, source_index);
            } else if (source.active_priorities.front() != old_top) {
                m_ready_sources.erase({old_top, source_index});
                m_ready_sources.emplace(source.active_priorities.front(), source_index);
            }
        }
        notify_worker = source_index == m_external_source || source.task_count > 1;
    }
    if (notify_worker)
        m_cv.notify_one();
}
