#pragma once

#include <chrono>
#include <filesystem>
#include <string>

auto executable_directory() -> std::filesystem::path;
// Common to logs and captures: process-start local time, then process ID.
auto process_run_id() -> const std::string&;
// Local time as YYYYMMDD-HHMMSS, leading file names so they sort by time.
auto file_name_local_time(std::chrono::system_clock::time_point time) -> std::string;

// Atomically publish a completed file on the same filesystem.
auto replace_file(const std::filesystem::path& staged, const std::filesystem::path& target) -> void;
