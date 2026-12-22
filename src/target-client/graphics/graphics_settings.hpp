#pragma once

#include <array>
#include <cstdint>
#include <filesystem>

namespace graphics {
constexpr float k_frame_rate_limit_low{30}, k_frame_rate_limit_high{360};

// How finished frames reach the display. On waits for the display's refresh (FIFO). Mailbox draws
// freely and the newest frame replaces the one waiting. Off shows each frame at once, which tears
// (immediate). Modes the device lacks fall back to on.
enum class vertical_sync_mode : std::uint8_t {
    on,
    mailbox,
    off,
    count,
};
constexpr std::array k_vertical_sync_modes{vertical_sync_mode::on, vertical_sync_mode::mailbox, vertical_sync_mode::off};

// Windowed fullscreen is a borderless window covering the monitor the window is mostly on, at the
// desktop's resolution.
enum class display_mode : std::uint8_t {
    windowed,
    windowed_fullscreen,
    count,
};
constexpr std::array k_display_modes{display_mode::windowed, display_mode::windowed_fullscreen};

// Player graphics settings, stored as graphics_settings.json beside keymap.json. The frame rate
// limit keeps its value while it is off.
struct graphics_settings {
    display_mode       display{display_mode::windowed};
    vertical_sync_mode vertical_sync{vertical_sync_mode::on};
    bool               wz_frame_rate_limited{};
    float              frame_rate_limit{60};

    auto operator==(const graphics_settings&) const -> bool = default;
};

// A missing file yields the defaults; malformed JSON throws serial::error.
auto graphics_settings_load(const std::filesystem::path& file) -> graphics_settings;
auto graphics_settings_save(const std::filesystem::path& file, const graphics_settings& settings) -> void;
}
