#include "gameplay/vessel.hpp"

auto valid_vessel_snapshot(const vessel_snapshot& value) noexcept -> bool {
    if (!std::isfinite(value.time) || value.time < 0 || value.vessels.size() > k_max_vessels)
        return false;
    vessel_id last{};
    for (const auto& vessel : value.vessels) {
        if (!vessel.id || vessel.id <= last || !vessel.owner || !vessel.layout_revision || !std::isfinite(glm::dot(vessel.rotation, vessel.rotation)) ||
            std::abs(glm::dot(vessel.rotation, vessel.rotation) - 1) > 0.001f)
            return false;
        for (int i = 0; i < 3; ++i)
            if (!std::isfinite(vessel.position[i]) || !std::isfinite(vessel.linear_velocity[i]) || !std::isfinite(vessel.angular_velocity[i]))
                return false;
        last = vessel.id;
    }
    return true;
}

auto interpolate_vessels(const vessel_snapshot& previous, const vessel_snapshot& next, double time) -> std::vector<vessel_state> {
    // Membership always comes from the latest server snapshot. No extrapolation or client physics.
    auto        result = next.vessels;
    const float alpha  = next.time > previous.time ? static_cast<float>(std::clamp((time - previous.time) / (next.time - previous.time), 0.0, 1.0)) : 1.0f;
    size_t      i{};
    for (auto& vessel : result) {
        while (i < previous.vessels.size() && previous.vessels[i].id < vessel.id)
            ++i;
        if (i == previous.vessels.size() || previous.vessels[i].id != vessel.id)
            continue;
        const auto& old = previous.vessels[i];
        if (old.layout_revision != vessel.layout_revision)
            continue;
        vessel.position         = glm::mix(old.position, vessel.position, static_cast<double>(alpha));
        vessel.rotation         = glm::normalize(glm::slerp(old.rotation, vessel.rotation, alpha));
        vessel.linear_velocity  = glm::mix(old.linear_velocity, vessel.linear_velocity, alpha);
        vessel.angular_velocity = glm::mix(old.angular_velocity, vessel.angular_velocity, alpha);
    }
    return result;
}
