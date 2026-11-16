#pragma once
#include <optional>
// The combined binary and the dedicated headless target share this implementation.
auto handle_headless_cli(int argc, const char** argv) -> std::optional<int>;
