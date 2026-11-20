#pragma once
#include "pch.hpp"

using ship_id                          = uint64_t;
inline constexpr size_t    k_max_ships = 64;
inline constexpr glm::vec3 k_ship_half_extent{1, 0.5f, 2};
inline constexpr float     k_ship_mass = 1000;

// Wire/gameplay values, never Jolt IDs or client render handles.
struct ship_state {
    ship_id    id{};
    uint64_t   owner{};
    glm::dvec3 position{};
    glm::quat  rotation{1, 0, 0, 0};
    glm::vec3  linear_velocity{}, angular_velocity{};
};
struct ship_snapshot {
    uint64_t                tick{};
    double                  time{};
    std::vector<ship_state> ships; // Complete membership, sorted by server ID; absence means despawn.
};
auto valid_ship_snapshot(const ship_snapshot& value) noexcept -> bool;
auto interpolate_ships(const ship_snapshot& previous, const ship_snapshot& next, double time) -> std::vector<ship_state>;
