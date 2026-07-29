#pragma once

#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

// General-purpose task queue backed by a small, fixed pool of worker threads — for any case where
// work needs to happen off the main thread but doesn't warrant its own dedicated thread (unlike,
// say, a long-lived single-purpose worker). First consumer: world_chunk_stream, which used to own
// one std::jthread per instance — fine for a handful of terrain grid slots, but a 3D grid can mean
// hundreds of slots, and hundreds of OS threads mostly sitting idle is real, avoidable overhead.
// Tasks are plain `std::function<void()>` closures, run in submission order per worker but with no
// ordering guarantee *across* workers — callers that need results back use their own
// mutex-guarded state (see world_chunk_stream) rather than this class returning a future, since
// nothing here needs anything fancier than "run this eventually, somewhere."
//
// Lifetime note for callers: a task closure often captures a pointer/reference into the object that
// submitted it. Letting already-queued tasks finish rather than abandoning them (see worker_loop)
// means it's safe to destroy a thread_pool while such objects are still alive; it is NOT safe the
// other way around — anything a submitted task might dereference must outlive the pool, and
// nothing can be assumed drained until the pool has actually been torn down. When a thread_pool
// outlives the objects that submit to it (e.g. one owned by a long-lived `application`, shared by
// game_state's short-lived terrain_slots — a submitted task captures a `world_chunk_stream*` into
// them), destroying it as a member isn't enough: call shutdown() explicitly *before* those objects
// are destroyed, since the pool's own destructor won't run until much later. Where a thread_pool is
// instead declared as a member/local *after* everything its tasks capture pointers into, ordinary
// C++ destruction order (reverse of declaration) already tears it down first automatically, and
// shutdown() is redundant (though still safe to call — see its own comment).
class thread_pool {
public:
    explicit thread_pool(std::size_t worker_count);
    // Defaults to hardware_concurrency (clamped to at least 1) — a reasonable choice for CPU-bound
    // generation work with nothing else competing for cores; callers with a more specific need can
    // use the explicit-count constructor instead.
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
    // entire remaining backlog takes" — the latter mattered in practice: hundreds of queued terrain
    // chunks (each a real, non-trivial generation call) made a plain drain-to-empty shutdown take
    // minutes. Idempotent (a second call is a harmless no-op, checked via std::jthread::joinable())
    // — safe to call explicitly and still let the destructor call it again. submit() after
    // shutdown() silently queues work that will now never run (no workers left to pick it up); this
    // class has no "reopen" operation, since nothing today needs a pool back after deliberately
    // shutting it down.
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
