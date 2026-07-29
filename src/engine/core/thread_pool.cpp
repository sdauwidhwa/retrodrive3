#include "engine/core/thread_pool.hpp"

#include <algorithm>

thread_pool::thread_pool(std::size_t worker_count) {
    m_workers.reserve(worker_count);
    for (std::size_t i = 0; i < worker_count; ++i)
        m_workers.emplace_back([this](std::stop_token stop_token) { worker_loop(stop_token); });
}

thread_pool::thread_pool()
    : thread_pool(std::max<std::size_t>(1, std::thread::hardware_concurrency())) {}

thread_pool::~thread_pool() {
    shutdown();
}

auto thread_pool::shutdown() -> void {
    // Same two-step shutdown as world_chunk_stream's old dedicated-thread pattern (request_stop on
    // every worker, then wake everyone) — each worker's own wait() call below observes its own
    // jthread-assigned stop_token, so this correctly signals all of them, not just one.
    for (std::jthread& worker : m_workers)
        worker.request_stop();
    m_cv.notify_all();
    // Explicit join (rather than just letting a later ~jthread do it): callers of shutdown() need
    // every worker actually finished — not merely notified — before this returns (see this
    // function's own doc comment on why that matters when a thread_pool outlives its callers).
    // joinable() guards the case shutdown() runs twice (once explicitly, once from ~thread_pool).
    for (std::jthread& worker : m_workers) {
        if (worker.joinable())
            worker.join();
    }
}

auto thread_pool::submit(std::function<void()> task) -> void {
    std::lock_guard lock(m_mutex);
    m_queue.push_back(std::move(task));
    m_cv.notify_one();
}

auto thread_pool::worker_loop(std::stop_token stop_token) -> void {
    while (true) {
        std::function<void()> task;
        {
            std::unique_lock lock(m_mutex);
            m_cv.wait(lock, stop_token, [this] { return !m_queue.empty(); });
            // wait(lock, stoken, pred) does one final `return pred()` once stop is requested (see
            // world_chunk_stream's own note on this exact behavior) — so without this explicit
            // re-check, a worker would keep picking up and running queued tasks for as long as the
            // queue stays non-empty, fully draining a potentially large backlog before it actually
            // stops. shutdown() needs a bounded wait (whatever's *already executing* finishing,
            // which can't be preempted — not "however long the entire remaining queue takes"), so
            // once stop is requested, abandon anything not yet started rather than draining it.
            if (stop_token.stop_requested())
                return;
            task = std::move(m_queue.front());
            m_queue.pop_front();
        }
        task();
    }
}
