#pragma once

#include <functional>
#include <utility>


class defer {
public:
    std::function<void()> m_proc = [] {};

    template <typename T>
    defer(T&& proc)
        : m_proc(std::forward<T>(proc)) {}
    ~defer() {
        m_proc();
    }
};