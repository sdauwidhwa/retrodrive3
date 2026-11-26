#include "platform_specific.hpp"
#include "exception.hpp"
#include <chrono>
#include <fmt/format.h>
#ifndef _WIN32
#include <unistd.h>
#endif

namespace {
const auto process_started = std::chrono::system_clock::now();
}

auto process_run_id() -> const std::string& {
    static const std::string id = [] {
#ifdef _WIN32
        const auto pid = GetCurrentProcessId();
#else
        const auto pid = getpid();
#endif
        const auto started_us = std::chrono::duration_cast<std::chrono::microseconds>(process_started.time_since_epoch()).count();
        return fmt::format("{}_{}", pid, started_us);
    }();
    return id;
}

auto executable_directory() -> std::filesystem::path {
#ifdef _WIN32
    std::array<wchar_t, 32768> v_path{};
    const auto                 length = GetModuleFileNameW(nullptr, v_path.data(), static_cast<DWORD>(v_path.size()));
    if (length == 0 || length == v_path.size())
        throw engine_exception(engine_error_code::executable_location_unavailable);
    return std::filesystem::path(std::wstring_view(v_path.data(), length)).parent_path();
#elif defined(__linux__)
    return std::filesystem::read_symlink("/proc/self/exe").parent_path();
#else
    return std::filesystem::current_path();
#endif
}

auto replace_file(const std::filesystem::path& staged, const std::filesystem::path& target) -> void {
#ifdef _WIN32
    if (!MoveFileExW(staged.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        throw std::filesystem::filesystem_error("publish file", staged, target, std::error_code(GetLastError(), std::system_category()));
#else
    std::filesystem::rename(staged, target);
#endif
}
