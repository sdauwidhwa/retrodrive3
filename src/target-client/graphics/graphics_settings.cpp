#include "graphics/graphics_settings.hpp"
#include "utils/serial/json.hpp"
#include <cmath>
#include <fmt/format.h>
#include <fstream>
#include <sstream>

namespace graphics {
auto graphics_settings_load(const std::filesystem::path& file) -> graphics_settings {
    std::ifstream in(file, std::ios::binary);
    if (!in)
        return {};
    std::stringstream text;
    text << in.rdbuf();
    auto settings = serial::from_json<graphics_settings>(text.str());
    if (!std::isfinite(settings.frame_rate_limit))
        settings.frame_rate_limit = graphics_settings{}.frame_rate_limit;
    settings.frame_rate_limit = std::clamp(settings.frame_rate_limit, k_frame_rate_limit_low, k_frame_rate_limit_high);
    return settings;
}

auto graphics_settings_save(const std::filesystem::path& file, const graphics_settings& settings) -> void {
    std::filesystem::create_directories(file.parent_path());
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out << serial::to_json(settings);
    if (!out)
        throw std::runtime_error(fmt::format("cannot write {}", file.string()));
}
}
