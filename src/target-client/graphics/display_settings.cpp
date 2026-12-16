#include "graphics/display_settings.hpp"
#include "serial/json.hpp"
#include <cmath>
#include <fmt/format.h>
#include <fstream>
#include <sstream>

namespace graphics {
auto display_settings_load(const std::filesystem::path& file) -> display_settings {
    std::ifstream in(file, std::ios::binary);
    if (!in)
        return {};
    std::stringstream text;
    text << in.rdbuf();
    auto settings = serial::from_json<display_settings>(text.str());
    if (!std::isfinite(settings.frame_rate_limit))
        settings.frame_rate_limit = display_settings{}.frame_rate_limit;
    settings.frame_rate_limit = std::clamp(settings.frame_rate_limit, k_frame_rate_limit_low, k_frame_rate_limit_high);
    return settings;
}

auto display_settings_save(const std::filesystem::path& file, const display_settings& settings) -> void {
    std::filesystem::create_directories(file.parent_path());
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out << serial::to_json(settings);
    if (!out)
        throw std::runtime_error(fmt::format("cannot write {}", file.string()));
}
}
