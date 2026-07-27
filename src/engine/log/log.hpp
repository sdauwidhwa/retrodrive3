#pragma once

#include "engine/log/log_sink.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <utility>

#include <fmt/format.h>

enum class log_level : std::uint8_t {
    trace,
    debug,
    info,
    warn,
    error,
};

namespace log_detail {

inline auto level_name(log_level level) noexcept -> const char* {
    switch (level) {
    case log_level::trace:
        return "TRACE";
    case log_level::debug:
        return "DEBUG";
    case log_level::info:
        return "INFO";
    case log_level::warn:
        return "WARN";
    case log_level::error:
        return "ERROR";
    }
    return "?";
}

} // namespace log_detail

// Formats into a fixed 512-byte stack buffer via fmt::format_to_n (never allocates, never grows —
// an overlong line is truncated rather than dropped) and writes it to this thread's own log file,
// flushed immediately (see log_sink::write_line). fmt::format_string<Args...> checks the format
// string against Args at compile time, so a malformed format string is a compile error here
// rather than the one runtime exception fmt::format_to_n could otherwise throw; the try/catch
// below exists only to guarantee this stays noexcept end to end against anything unexpected
// (e.g. a user-defined formatter for some future argument type throwing) — a logging call must
// never become a new failure.
template <typename... Args>
auto log_line(log_level level, fmt::format_string<Args...> format, Args&&... args) noexcept -> void {
    std::array<char, 8192> buffer{};
    std::size_t           written = 0;

    try {
        const auto prefix_result  = fmt::format_to_n(buffer.data(), buffer.size(), "[{}] ", log_detail::level_name(level));
        const auto message_result = fmt::format_to_n(
            prefix_result.out,
            buffer.size() - static_cast<std::size_t>(prefix_result.out - buffer.data()),
            format,
            std::forward<Args>(args)...);
        written = static_cast<std::size_t>(message_result.out - buffer.data());
    } catch (...) {
        static constexpr std::string_view fallback = "[log formatting error]";
        written                                    = std::min(fallback.size(), buffer.size());
        std::copy_n(fallback.data(), written, buffer.data());
    }

    log_sink::instance().write_line(std::span<const char>{buffer.data(), written});
}

template <typename... Args>
auto log_trace(fmt::format_string<Args...> format, Args&&... args) noexcept -> void {
    log_line(log_level::trace, format, std::forward<Args>(args)...);
}

template <typename... Args>
auto log_debug(fmt::format_string<Args...> format, Args&&... args) noexcept -> void {
    log_line(log_level::debug, format, std::forward<Args>(args)...);
}

template <typename... Args>
auto log_info(fmt::format_string<Args...> format, Args&&... args) noexcept -> void {
    log_line(log_level::info, format, std::forward<Args>(args)...);
}

template <typename... Args>
auto log_warn(fmt::format_string<Args...> format, Args&&... args) noexcept -> void {
    log_line(log_level::warn, format, std::forward<Args>(args)...);
}

template <typename... Args>
auto log_error(fmt::format_string<Args...> format, Args&&... args) noexcept -> void {
    log_line(log_level::error, format, std::forward<Args>(args)...);
}
