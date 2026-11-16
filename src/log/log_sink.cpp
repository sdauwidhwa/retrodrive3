#include "log/log_sink.hpp"
#include "core/thread_index.hpp"
#include "utils/platform_specific.hpp"

#include <fmt/format.h>

namespace {

std::filesystem::path g_log_directory{"logs"};

} // namespace

auto set_log_directory(std::filesystem::path directory) noexcept -> void {
    g_log_directory = std::move(directory);
}

log_sink::log_sink() noexcept {
    try {
        std::error_code error_code;
        std::filesystem::create_directories(g_log_directory, error_code);

        const auto path = g_log_directory / fmt::format("process_{}_thread_{}.log", process_run_id(), this_thread_index());
        m_p_file        = std::fopen(path.string().c_str(), "wb");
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

auto log_sink::write_line(std::span<const char> bytes) noexcept -> void {
    if (!m_p_file)
        return;

    std::fwrite(bytes.data(), 1, bytes.size(), m_p_file);
    std::fputc('\n', m_p_file);
    std::fflush(m_p_file);
}
