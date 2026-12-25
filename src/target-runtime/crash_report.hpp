#pragma once
#include <filesystem>
#include <string_view>

// docs/build_system.md#crash-reports. A report names each frame by its module and the address
// within it, under the build ID, so that build's secret symbols can name the frames later
// (scripts/symbolize_crash_report.py). Reports go to stderr and to the report file, once set.

// Covers std::terminate, invalid memory access and abort. The build ID must outlive the process.
auto install_crash_handlers(std::string_view build_id) -> void;
auto set_crash_report_file(const std::filesystem::path& path) -> void;
// Within CPPTRACE_CATCH: the trace from where the exception was thrown.
auto report_current_exception() noexcept -> void;
