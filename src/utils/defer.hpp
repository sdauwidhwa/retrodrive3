#pragma once

#include <functional>
#include <utility>

template <typename F>
class [[nodiscard]] defer {
    F m_proc;

public:
    explicit defer(F proc)
        : m_proc(std::move(proc)) {}

    defer(const defer&) = delete;
    defer& operator=(const defer&) = delete;
    defer(defer&&) = delete;
    defer& operator=(defer&&) = delete;

    ~defer() noexcept {
        m_proc();
    }
};