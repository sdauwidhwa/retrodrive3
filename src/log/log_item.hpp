#pragma once

#include "perf/context.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

enum class log_level : std::uint8_t { trace, debug, message, warning, error, fatal_error };
enum class log_domain : std::uint8_t { engine, gameplay };

struct log_position {
    perf_clock::time_point time{};
    std::uint32_t          thread{};
    perf_context           context{};
};

struct log_item {
    std::uint64_t id{};
    log_position  position{};
    log_level     level{};
    log_domain    domain{};
    std::string   message;
};

auto log_level_name(log_level level) noexcept -> std::string_view;
auto log_domain_name(log_domain domain) noexcept -> std::string_view;
auto record_log(log_level level, log_domain domain, std::string_view message) noexcept -> void;

// Refresh only when the retained history changes. The viewer owns its copy.
auto refresh_log_history(std::uint64_t& revision, std::vector<log_item>& items) -> void;
