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

// On 64-bit Windows, __stdcall is the platform's default calling convention,
// so this would duplicate the specialization above. It is a distinct function
// type only on 32-bit x86.
#if defined(_WIN32) && (defined(_M_IX86) || defined(__i386__))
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
