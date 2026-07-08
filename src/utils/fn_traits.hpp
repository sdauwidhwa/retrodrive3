#pragma once
#include <tuple>
#include <type_traits>

namespace detail {

template <typename TFunc>
struct fn_traits;

template <typename R, typename... Args>
struct fn_traits<R (*)(Args...)> {
    using last_arg = std::tuple_element_t<sizeof...(Args) - 1, std::tuple<Args...>>;
};

#ifdef _WIN32
template <typename R, typename... Args>
struct fn_traits<R(__stdcall*)(Args...)> {
    using last_arg = std::tuple_element_t<sizeof...(Args) - 1, std::tuple<Args...>>;
};
#endif

template <typename R, typename C, typename... Args>
struct fn_traits<R (C::*)(Args...) const> {
    using last_arg = std::tuple_element_t<sizeof...(Args) - 1, std::tuple<Args...>>;
};

template <typename R, typename C, typename... Args>
struct fn_traits<R (C::*)(Args...)> {
    using last_arg = std::tuple_element_t<sizeof...(Args) - 1, std::tuple<Args...>>;
};

template <typename T>
    requires std::is_class_v<T>
struct fn_traits<T> : fn_traits<decltype(&T::operator())> {};

} // namespace detail
