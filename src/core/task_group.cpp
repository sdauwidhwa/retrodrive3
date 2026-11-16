#include "core/task_group.hpp"
#include "core/thread_pool.hpp"

#include <algorithm>
#include <condition_variable>
#include <exception>
#include <mutex>
#include <unordered_map>

struct task_group::state {
    struct job {
        std::function<void()> function;
        bool                  running{};
    };
    // The pool owns this ticket; destruction of an unstarted task (pool shutdown) removes the
    // corresponding group job as well. Waiting never depends on a stopped worker consuming it.
    struct ticket {
        std::shared_ptr<state> owner;
        std::shared_ptr<job>   value;
        ~ticket() {
            std::function<void()> retired;
            {
                std::scoped_lock lock(owner->mutex);
                if (!value->running) {
                    retired = std::move(value->function);
                    owner->jobs.erase(value.get());
                }
            }
            retired = {};
            owner->cv.notify_all();
        }
    };
    mutable std::mutex                             mutex;
    std::condition_variable                        cv;
    std::stop_source                               stop;
    std::unordered_map<job*, std::shared_ptr<job>> jobs;
    std::exception_ptr                             failure;
    std::vector<std::weak_ptr<state>>              children;
    std::weak_ptr<state>                           parent;
    bool                                           attached{};
    bool                                           closed{};
};

task_group::task_group()
    : m_state(std::make_shared<state>()) {}
task_group::~task_group() { cancel_and_wait(); }

auto task_group::submit(thread_pool& pool, std::function<void()> function, int32_t priority, const char* name, std::source_location location) -> bool {
    auto value      = std::make_shared<state::job>();
    value->function = std::move(function);
    auto ticket     = std::make_shared<state::ticket>();
    ticket->owner   = m_state;
    ticket->value   = value;
    {
        std::scoped_lock lock(m_state->mutex);
        if (m_state->closed)
            return false;
        m_state->jobs.emplace(value.get(), value);
    }
    pool.submit([ticket] {
        const auto&           owner = ticket->owner;
        const auto&           value = ticket->value;
        std::function<void()> function;
        {
            std::scoped_lock lock(owner->mutex);
            if (owner->closed || !value->function)
                return;
            value->running = true;
            function       = std::move(value->function);
        }
        std::exception_ptr failure;
        try {
            function();
        } catch (...) {
            failure = std::current_exception();
        }
        // Release the callback's captured references before reporting completion to the owner.
        function = {};
        {
            std::scoped_lock lock(owner->mutex);
            if (failure && !owner->failure)
                owner->failure = failure;
            value->running = false;
            owner->jobs.erase(value.get());
        }
        owner->cv.notify_all();
    },
                priority,
                name,
                location);
    return true;
}

auto task_group::cancel_and_wait() noexcept -> void { close_state(m_state); }
auto task_group::close_state(const std::shared_ptr<state>& m_state) noexcept -> void {
    {
        std::scoped_lock lock(m_state->mutex);
        m_state->closed = true;
    }
    m_state->stop.request_stop();
    for (size_t i = 0;; ++i) {
        std::shared_ptr<state> child;
        {
            std::scoped_lock lock(m_state->mutex);
            if (i >= m_state->children.size())
                break;
            child = m_state->children[i].lock();
        }
        if (child)
            close_state(child);
    }
    for (;;) {
        std::function<void()> retired;
        {
            std::scoped_lock lock(m_state->mutex);
            const auto       found = std::find_if(m_state->jobs.begin(), m_state->jobs.end(), [](const auto& entry) { return !entry.second->running; });
            if (found == m_state->jobs.end())
                break;
            retired = std::move(found->second->function);
            m_state->jobs.erase(found);
        }
        // Destruction can release arbitrary captured resources; never hold the group lock here.
        retired = {};
    }
    m_state->cv.notify_all();
    std::unique_lock lock(m_state->mutex);
    m_state->cv.wait(lock, [&] { return m_state->jobs.empty(); });
}

auto task_group::wait() -> void {
    std::unique_lock lock(m_state->mutex);
    m_state->cv.wait(lock, [&] { return m_state->jobs.empty(); });
    const auto failure = m_state->failure;
    lock.unlock();
    if (failure)
        std::rethrow_exception(failure);
}
auto task_group::rethrow_if_failed() const -> void {
    std::exception_ptr failure;
    {
        std::scoped_lock lock(m_state->mutex);
        failure = m_state->failure;
    }
    if (failure)
        std::rethrow_exception(failure);
}
auto task_group::wz_closed() const noexcept -> bool {
    std::scoped_lock lock(m_state->mutex);
    return m_state->closed;
}
auto task_group::stop_token() const noexcept -> std::stop_token { return m_state->stop.get_token(); }

auto task_group::attach_to(task_group& parent) -> void {
    static std::mutex topology_mutex;
    std::scoped_lock  topology(topology_mutex);
    for (auto cursor = parent.m_state; cursor;) {
        if (cursor == m_state)
            throw std::logic_error("task group ownership cycle");
        std::shared_ptr<state> next;
        {
            std::scoped_lock lock(cursor->mutex);
            next = cursor->parent.lock();
        }
        cursor = std::move(next);
    }
    bool closed;
    {
        std::scoped_lock lock(m_state->mutex, parent.m_state->mutex);
        if (m_state->attached || !m_state->jobs.empty())
            throw std::logic_error("attach task group before submitting work");
        closed = parent.m_state->closed;
        if (!closed) {
            std::erase_if(parent.m_state->children, [](const auto& child) { return child.expired(); });
            parent.m_state->children.push_back(m_state);
        }
        m_state->parent   = parent.m_state;
        m_state->attached = true;
    }
    if (closed)
        cancel_and_wait();
}
