#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <source_location>
#include <stop_token>

class thread_pool;

// One owner's background work on a shared pool. Closing releases queued captures immediately,
// prevents new submissions, and joins running callbacks before the owner's members are destroyed.
// Declare this last in an owner, or explicitly close it before destroying callback dependencies.
class task_group {
public:
    task_group();
    ~task_group();
    task_group(const task_group&)                    = delete;
    auto operator=(const task_group&) -> task_group& = delete;

    auto               submit(thread_pool& pool, std::function<void()> function, int32_t priority = 0, const char* name = "task", std::source_location location = std::source_location::current()) -> bool;
    auto               cancel_and_wait() noexcept -> void;
    auto               wait() -> void;
    auto               rethrow_if_failed() const -> void;
    auto               attach_to(task_group& parent) -> void;
    [[nodiscard]] auto wz_closed() const noexcept -> bool;
    [[nodiscard]] auto stop_token() const noexcept -> std::stop_token;

private:
    struct state;
    static auto            close_state(const std::shared_ptr<state>& value) noexcept -> void;
    std::shared_ptr<state> m_state;
};
