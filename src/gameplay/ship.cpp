#include "gameplay/ship.hpp"

auto valid_ship_snapshot(const ship_snapshot& value) noexcept -> bool {
    if (!std::isfinite(value.time) || value.time < 0 || value.ships.size() > k_max_ships)
        return false;
    ship_id last{};
    for (const auto& ship : value.ships) {
        if (!ship.id || ship.id <= last || !ship.owner || !std::isfinite(glm::dot(ship.rotation, ship.rotation)) ||
            std::abs(glm::dot(ship.rotation, ship.rotation) - 1) > 0.001f)
            return false;
        for (int i = 0; i < 3; ++i)
            if (!std::isfinite(ship.position[i]) || !std::isfinite(ship.linear_velocity[i]) || !std::isfinite(ship.angular_velocity[i]))
                return false;
        last = ship.id;
    }
    return true;
}

auto interpolate_ships(const ship_snapshot& previous, const ship_snapshot& next, double time) -> std::vector<ship_state> {
    // Membership always comes from the latest server snapshot. No extrapolation or client physics.
    auto        result = next.ships;
    const float alpha  = next.time > previous.time ? static_cast<float>(std::clamp((time - previous.time) / (next.time - previous.time), 0.0, 1.0)) : 1.0f;
    size_t      i{};
    for (auto& ship : result) {
        while (i < previous.ships.size() && previous.ships[i].id < ship.id)
            ++i;
        if (i == previous.ships.size() || previous.ships[i].id != ship.id)
            continue;
        const auto& old       = previous.ships[i];
        ship.position         = glm::mix(old.position, ship.position, static_cast<double>(alpha));
        ship.rotation         = glm::normalize(glm::slerp(old.rotation, ship.rotation, alpha));
        ship.linear_velocity  = glm::mix(old.linear_velocity, ship.linear_velocity, alpha);
        ship.angular_velocity = glm::mix(old.angular_velocity, ship.angular_velocity, alpha);
    }
    return result;
}
