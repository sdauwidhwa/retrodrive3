#pragma once

#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

// General-purpose task queue backed by a small, fixed pool of worker threads — for work that can
// happen off the main thread but does not warrant a dedicated long-lived worker per producer.
// Tasks are plain `std::function<void()>` closures, run in submission order per worker but with no
// ordering guarantee *across* workers. Callers that need results back own and synchronize their
// result state; this class deliberately exposes no future/result abstraction.
//
// Lifetime note for callers: shutdown() abandons tasks that have not started, but a task already
// executing runs to completion before shutdown() returns. Anything captured by pointer/reference
// must therefore remain alive until shutdown() has joined every worker. When an application-owned
// pool outlives a shorter-lived session/state object, call shutdown() before destroying that state;
// relying on the pool's later destructor is too late. If destruction order already tears the pool
// down first, an explicit shutdown() is redundant but safe.
class thread_pool {
public:
    explicit thread_pool(std::size_t worker_count);
    // Defaults to hardware_concurrency (clamped to at least 1), a general choice for CPU-bound
    // work; callers with a more specific concurrency budget can use the explicit-count constructor.
    thread_pool();
    ~thread_pool();

    thread_pool(const thread_pool&)                    = delete;
    auto operator=(const thread_pool&) -> thread_pool& = delete;
    thread_pool(thread_pool&&)                          = delete;
    auto operator=(thread_pool&&) -> thread_pool&       = delete;

    // Enqueues `task` to run on whichever worker picks it up next. Never blocks.
    auto submit(std::function<void()> task) -> void;

    // Stops every worker and joins them, but does NOT drain the queue first: whatever a worker is
    // already mid-execution on runs to completion (can't be preempted), but anything still only
    // queued — not yet picked up — is abandoned (see worker_loop). This bounds shutdown() to
    // roughly "however long the slowest currently-*running* task takes", not "however long the
    // entire remaining backlog takes." Idempotent (a second call is a harmless no-op, checked via
    // std::jthread::joinable()), so it is safe to call explicitly and still let the destructor call
    // it again. submit() after shutdown() silently queues work that will never run (no workers are
    // left to pick it up); there is no "reopen" operation after deliberate shutdown.
    auto shutdown() -> void;

private:
    auto worker_loop(std::stop_token stop_token) -> void;

    std::mutex                        m_mutex;
    std::condition_variable_any       m_cv;
    std::deque<std::function<void()>> m_queue;

    // Declared last: workers start running (and may immediately touch m_mutex/m_queue) as soon as
    // they're constructed, so everything above must already be alive.
    std::vector<std::jthread> m_workers;
};
