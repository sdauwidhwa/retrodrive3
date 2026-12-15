#include "log/log_sink.hpp"
#include "core/thread_index.hpp"
#include "utils/platform_specific.hpp"

#include <array>
#include <deque>
#include <fmt/format.h>
#include <mutex>
#ifdef _WIN32
#include <share.h>
#endif

namespace {

std::filesystem::path g_log_directory{"logs"};
constexpr auto        retention = std::chrono::minutes{5};
constexpr std::size_t max_items = 2048;

struct log_history {
    std::mutex           mutex;
    std::deque<log_item> items;
    std::uint64_t        revision{};

    auto prune(perf_clock::time_point now) -> void {
        while (!items.empty() && now - items.front().position.time >= retention) {
            items.pop_front();
            ++revision;
        }
    }
};

auto history() -> log_history& {
    static log_history value;
    return value;
}

} // namespace

auto set_log_directory(std::filesystem::path directory) noexcept -> void {
    g_log_directory = std::move(directory);
}

log_sink::log_sink() noexcept {
    try {
        std::error_code error_code;
        std::filesystem::create_directories(g_log_directory, error_code);

        const auto path = g_log_directory / fmt::format("process_{}_thread_{}.log", process_run_id(), this_thread_index());
#ifdef _WIN32
        m_p_file = _wfsopen(path.c_str(), L"wb", _SH_DENYNO);
#else
        m_p_file = std::fopen(path.c_str(), "wb");
#endif
    } catch (...) {
        m_p_file = nullptr;
    }
}

log_sink::~log_sink() {
    if (m_p_file)
        std::fclose(m_p_file);
}

auto log_sink::instance() noexcept -> log_sink& {
    thread_local log_sink s_sink;
    return s_sink;
}

auto log_level_name(log_level level) noexcept -> std::string_view {
    switch (level) {
    case log_level::trace:
        return "trace";
    case log_level::debug:
        return "debug";
    case log_level::message:
        return "message";
    case log_level::warning:
        return "warning";
    case log_level::error:
        return "error";
    case log_level::fatal_error:
        return "fatal_error";
    }
    return "unknown";
}

auto log_domain_name(log_domain domain) noexcept -> std::string_view {
    return domain == log_domain::gameplay ? "gameplay" : "engine";
}

auto record_log(log_level level, log_domain domain, std::string_view message) noexcept -> void {
    try {
        auto&            value = history();
        std::scoped_lock lock(value.mutex);
        const auto       now = perf_clock::now();
        value.prune(now);
        value.items.push_back({
            value.revision + 1,
            {now, this_thread_index(), t_perf_context},
            level,
            domain,
            std::string(message)
        });
        ++value.revision;
        if (value.items.size() > max_items)
            value.items.pop_front();
    } catch (...) {
        // Disk logging can still work when allocating an in-memory item fails.
    }
    log_sink::instance().write_line(level, domain, message);
}

auto refresh_log_history(std::uint64_t& revision, std::vector<log_item>& items) -> void {
    auto&            value = history();
    std::scoped_lock lock(value.mutex);
    value.prune(perf_clock::now());
    if (revision != value.revision) {
        items.assign(value.items.begin(), value.items.end());
        revision = value.revision;
    }
}

auto log_sink::write_line(log_level level, log_domain domain, std::string_view message) noexcept -> void {
    if (!m_p_file)
        return;

    constexpr std::array disk_levels{"TRACE", "DEBUG", "INFO", "WARN", "ERROR", "FATAL"};
    const auto           tag = log_domain_name(domain);
    std::fprintf(m_p_file, "[%s] [%.*s] ", disk_levels[static_cast<std::size_t>(level)], static_cast<int>(tag.size()), tag.data());
    while (!message.empty()) {
        const auto split = message.find_first_of("\r\n");
        const auto part  = message.substr(0, split);
        std::fwrite(part.data(), 1, part.size(), m_p_file);
        if (split == std::string_view::npos)
            break;
        std::fputc(' ', m_p_file);
        message.remove_prefix(split + 1);
    }
    std::fputc('\n', m_p_file);
    std::fflush(m_p_file);
}
