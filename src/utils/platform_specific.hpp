#pragma once

#include <filesystem>
#include <string>

auto executable_directory() -> std::filesystem::path;
// Common to logs and captures: process ID plus process-start time in epoch microseconds.
auto process_run_id() -> const std::string&;
