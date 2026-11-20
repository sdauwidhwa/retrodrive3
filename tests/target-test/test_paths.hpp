#pragma once
#include <filesystem>

// Test products keep the same cwd as the game; diagnostics have an explicit output root.
inline std::filesystem::path test_output_root{"test-output"};
inline auto                  test_output_path(const std::filesystem::path& relative) -> std::filesystem::path {
    return test_output_root / relative;
}
