#pragma once

#include <chrono>

// Cooperative CPU deadline. Callers check between indivisible operations; an upload or an atomic
// terrain handoff already in progress can finish beyond the deadline.
class frame_work_budget {
public:
    using clock = std::chrono::steady_clock;
    explicit frame_work_budget(clock::duration allowance, clock::time_point begin = clock::now()) noexcept
        : m_end(begin + allowance) {}
    [[nodiscard]] auto wz_expired(clock::time_point now = clock::now()) const noexcept -> bool { return now >= m_end; }

private:
    clock::time_point m_end;
};
