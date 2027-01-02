#include "gameplay/wind.hpp"

namespace {
constexpr double k_wind_speed       = 6.0;  // High above the ground, on average.
constexpr double k_wind_variation   = 0.2;  // Of the speed, between regions.
constexpr double k_wind_wavelength  = 6000.0;
constexpr double k_wind_half_height = 1.5;  // Above the ground, where half the speed is left.
constexpr double k_wind_calm        = 0.05; // Keeps the direction smooth where the noise turns over.
}

auto wind_at(uint64_t seed, glm::dvec3 position, const terrain_system::environment_reading& air) -> glm::vec3 {
    const auto weight = glm::length(air.gravity);
    if (!(weight > 0) || !(air.air_density > 0))
        return {};
    const auto height = terrain_system::generated_signed_distance(seed, position, 0);
    if (!(height > 0))
        return {};
    const auto noise  = [&](uint64_t salt) { return terrain_system::value_noise(seed, position, k_wind_wavelength, salt); };
    const auto up     = -air.gravity / weight;
    auto       along  = glm::dvec3{noise(0x317d01ULL), noise(0x317d02ULL), noise(0x317d03ULL)};
    along            -= up * glm::dot(along, up);
    const auto speed  = k_wind_speed * (1 + k_wind_variation * noise(0x317d04ULL)) * height / (height + k_wind_half_height);
    return glm::vec3{along * (speed / std::sqrt(glm::dot(along, along) + k_wind_calm * k_wind_calm))};
}
