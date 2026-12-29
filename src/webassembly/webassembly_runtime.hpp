#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

// docs/game_data.md#runtime. One engine serves the process, configured so a module gives the
// same results on every machine: NaNs canonicalized, fuel instead of time, no threads.

struct webassembly_error : std::runtime_error {
    using std::runtime_error::runtime_error;
};

using webassembly_value = std::variant<int32_t, int64_t, float, double>;

// The calling instance, inside a host function. Memory is copied, never shared
// (docs/game_data.md#host-interface); a range outside the module's memory traps it.
class webassembly_caller {
public:
    explicit webassembly_caller(void* p_caller)
        : m_p_caller(p_caller) {}
    auto read(uint32_t address, std::span<std::byte> destination) const -> void;
    auto write(uint32_t address, std::span<const std::byte> source) -> void;
    // For work the host does on the module's behalf, which fuel does not otherwise count.
    auto charge(uint64_t fuel) -> void;

    template <class Value>
        requires std::is_trivially_copyable_v<Value>
    auto read_array(uint32_t address, uint32_t count) const -> std::vector<Value> {
        std::vector<Value> values(count);
        read(address, std::as_writable_bytes(std::span{values}));
        return values;
    }
    template <class Value>
        requires std::is_trivially_copyable_v<Value>
    auto write_array(uint32_t address, std::span<const Value> values) -> void {
        write(address, std::as_bytes(values));
    }

private:
    void* m_p_caller;
};

struct webassembly_host_function {
    std::string                                                                                                module, name;
    std::vector<webassembly_value>                                                                             parameters, results; // Only the alternative held matters.
    std::function<void(webassembly_caller&, std::span<const webassembly_value>, std::span<webassembly_value>)> call;
};

template <class Value>
concept webassembly_scalar = std::is_same_v<Value, int32_t> || std::is_same_v<Value, uint32_t> || std::is_same_v<Value, int64_t> || std::is_same_v<Value, uint64_t> ||
                             std::is_same_v<Value, float> || std::is_same_v<Value, double>;

namespace webassembly_detail {
template <webassembly_scalar Value>
auto to_value(Value value) -> webassembly_value {
    if constexpr (std::is_same_v<Value, uint32_t>)
        return static_cast<int32_t>(value);
    else if constexpr (std::is_same_v<Value, uint64_t>)
        return static_cast<int64_t>(value);
    else
        return value;
}
template <webassembly_scalar Value>
auto from_value(const webassembly_value& value) -> Value {
    if constexpr (std::is_same_v<Value, uint32_t>)
        return static_cast<uint32_t>(std::get<int32_t>(value));
    else if constexpr (std::is_same_v<Value, uint64_t>)
        return static_cast<uint64_t>(std::get<int64_t>(value));
    else
        return std::get<Value>(value);
}
template <class Function>
struct host_signature : host_signature<decltype(&Function::operator())> {};
template <class Class, class Result, class... Parameters>
struct host_signature<Result (Class::*)(Parameters...) const> {
    using result     = Result;
    using parameters = std::tuple<Parameters...>;
};
template <class Class, class Result, class... Parameters>
struct host_signature<Result (Class::*)(Parameters...)> : host_signature<Result (Class::*)(Parameters...) const> {};
template <class Class, class Result, class... Parameters>
struct host_signature<Result (Class::*)(webassembly_caller&, Parameters...) const> {
    using result                    = Result;
    using parameters                = std::tuple<Parameters...>;
    static constexpr bool wz_caller = true;
};
template <class Class, class Result, class... Parameters>
struct host_signature<Result (Class::*)(webassembly_caller&, Parameters...)> : host_signature<Result (Class::*)(webassembly_caller&, Parameters...) const> {};
template <class Signature>
constexpr bool wz_takes_caller = requires { Signature::wz_caller; };
} // namespace webassembly_detail

// Wraps a callable taking and returning scalars as an import; it may take a webassembly_caller&
// first. Throwing from it traps the module.
template <class Function>
auto make_webassembly_host_function(std::string module, std::string name, Function function) -> webassembly_host_function {
    using signature                = webassembly_detail::host_signature<Function>;
    using result                   = typename signature::result;
    constexpr bool wz_takes_caller = webassembly_detail::wz_takes_caller<signature>;
    return [&]<class... Parameters>(std::tuple<Parameters...>*) {
        static_assert((webassembly_scalar<Parameters> && ...));
        static_assert(std::is_void_v<result> || webassembly_scalar<result>);
        webassembly_host_function host{
            .module     = std::move(module),
            .name       = std::move(name),
            .parameters = {webassembly_detail::to_value(Parameters{})...},
            .results    = {},
            .call       = [function = std::move(function)](webassembly_caller& caller, std::span<const webassembly_value> arguments, std::span<webassembly_value> results) mutable {
                [&]<size_t... Indices>(std::index_sequence<Indices...>) {
                    const auto invoke = [&] {
                        if constexpr (wz_takes_caller)
                            return function(caller, webassembly_detail::from_value<Parameters>(arguments[Indices])...);
                        else
                            return function(webassembly_detail::from_value<Parameters>(arguments[Indices])...);
                    };
                    if constexpr (std::is_void_v<result>)
                        invoke();
                    else
                        results[0] = webassembly_detail::to_value(invoke());
                }(std::index_sequence_for<Parameters...>{});
            },
        };
        if constexpr (!std::is_void_v<result>)
            host.results.push_back(webassembly_detail::to_value(result{}));
        return host;
    }(static_cast<typename signature::parameters*>(nullptr));
}

struct webassembly_limits {
    uint64_t fuel{100'000'000};
    int64_t  memory_bytes{64 << 20};
};

class webassembly_module {
public:
    explicit webassembly_module(std::span<const uint8_t> code);
    ~webassembly_module();
    webassembly_module(const webassembly_module&)                    = delete;
    auto operator=(const webassembly_module&) -> webassembly_module& = delete;

    // Each call runs in a fresh instance, so nothing carries over from one call to the next.
    [[nodiscard]] auto call(std::string_view export_name, std::span<const webassembly_value> arguments, std::span<webassembly_host_function> host_functions, const webassembly_limits& limits) const -> std::vector<webassembly_value>;
    auto               exports_function(std::string_view export_name) const -> bool;

private:
    struct implementation;
    std::unique_ptr<implementation> m_implementation;
};
