#pragma once

#include <filesystem>

namespace graphics {
constexpr float k_frame_rate_limit_low{10}, k_frame_rate_limit_high{1000};

// Player display settings, stored as display.json beside keymap.json. The limit keeps its value
// while it is off.
struct display_settings {
    bool  wz_vsync{true};
    bool  wz_frame_rate_limited{};
    float frame_rate_limit{60};

    auto operator==(const display_settings&) const -> bool = default;
};

// A missing file yields the defaults; malformed JSON throws serial::error.
auto display_settings_load(const std::filesystem::path& file) -> display_settings;
auto display_settings_save(const std::filesystem::path& file, const display_settings& settings) -> void;
}
