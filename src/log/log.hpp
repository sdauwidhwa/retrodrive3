#pragma once

#include "log/log_sink.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <utility>

#include <fmt/format.h>

// Formats into an 8,192-byte stack buffer before publishing a complete log item.
template <typename... Args>
auto log_line(log_level level, log_domain domain, fmt::format_string<Args...> format, Args&&... args) noexcept -> void {
    std::array<char, 8192> buffer{};
    std::size_t            written = 0;

    try {
        const auto result = fmt::format_to_n(buffer.data(), buffer.size(), format, std::forward<Args>(args)...);
        written = std::min(result.size, buffer.size());
    } catch (...) {
        static constexpr std::string_view fallback = "[log formatting error]";
        written                                    = std::min(fallback.size(), buffer.size());
        std::copy_n(fallback.data(), written, buffer.data());
    }

    record_log(level, domain, {buffer.data(), written});
}

template <typename... Args>
auto log_trace(fmt::format_string<Args...> format, Args&&... args) noexcept -> void {
    log_line(log_level::trace, log_domain::engine, format, std::forward<Args>(args)...);
}

template <typename... Args>
auto log_debug(fmt::format_string<Args...> format, Args&&... args) noexcept -> void {
    log_line(log_level::debug, log_domain::engine, format, std::forward<Args>(args)...);
}

template <typename... Args>
auto log_info(fmt::format_string<Args...> format, Args&&... args) noexcept -> void {
    log_line(log_level::message, log_domain::engine, format, std::forward<Args>(args)...);
}

template <typename... Args>
auto log_warn(fmt::format_string<Args...> format, Args&&... args) noexcept -> void {
    log_line(log_level::warning, log_domain::engine, format, std::forward<Args>(args)...);
}

template <typename... Args>
auto log_error(fmt::format_string<Args...> format, Args&&... args) noexcept -> void {
    log_line(log_level::error, log_domain::engine, format, std::forward<Args>(args)...);
}


template <typename... Args>
auto log_fatal(fmt::format_string<Args...> format, Args&&... args) noexcept -> void {
    log_line(log_level::fatal_error, log_domain::engine, format, std::forward<Args>(args)...);
}

template <typename... Args>
auto log_gameplay(log_level level, fmt::format_string<Args...> format, Args&&... args) noexcept -> void {
    log_line(level, log_domain::gameplay, format, std::forward<Args>(args)...);
}
