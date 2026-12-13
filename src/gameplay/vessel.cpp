#include "gameplay/vessel.hpp"

auto valid_vessel_snapshot(const vessel_snapshot& value) noexcept -> bool {
    if (value.vessels.size() > k_max_vessels || value.character_walkers.size() > k_max_character_walkers || value.cargo_crates.size() > k_max_cargo_crates || value.groups_sim_tick.size() > k_max_vessels + 1 ||
        value.groups_sim_physics.size() > k_max_vessels + 1)
        return false;
    group_sim_tick_id last_tick{};
    for (const auto& group : value.groups_sim_tick) {
        if (group.id <= last_tick || group.tick > value.tick)
            return false;
        last_tick = group.id;
    }
    const auto           find_tick = [&](group_sim_tick_id id) { return std::ranges::binary_search(value.groups_sim_tick, id, {}, &group_sim_tick_state::id); };
    group_sim_physics_id last_physics{};
    for (const auto& group : value.groups_sim_physics) {
        if (group.id <= last_physics || !find_tick(group.group_sim_tick) || !std::isfinite(glm::length(group.origin_velocity)))
            return false;
        last_physics = group.id;
    }
    const auto in_groups = [&](group_sim_tick_id tick, group_sim_physics_id id) {
        const auto physics = std::ranges::lower_bound(value.groups_sim_physics, id, {}, &group_sim_physics_state::id);
        return physics != value.groups_sim_physics.end() && physics->id == id && physics->group_sim_tick == tick;
    };
    const auto valid_carrier = [&](vessel_id carrier, vessel_id self) {
        return !carrier || (carrier != self && std::ranges::binary_search(value.vessels, carrier, {}, &vessel_state::id));
    };
    const auto unit = [](glm::quat q) { return std::isfinite(glm::dot(q, q)) && std::abs(glm::dot(q, q) - 1) <= 0.001f; };
    vessel_id  last{};
    for (const auto& vessel : value.vessels) {
        if (!in_groups(vessel.group_sim_tick, vessel.group_sim_physics) || !valid_carrier(vessel.carrier, vessel.id))
            return false;
        if (!vessel.id || vessel.id <= last || !vessel.owner || !vessel.layout_revision || !std::isfinite(glm::dot(vessel.rotation, vessel.rotation)) ||
            std::abs(glm::dot(vessel.rotation, vessel.rotation) - 1) > 0.001f)
            return false;
        for (int i = 0; i < 3; ++i)
            if (!std::isfinite(vessel.position[i]) || !std::isfinite(vessel.linear_velocity[i]) || !std::isfinite(vessel.angular_velocity[i]))
                return false;
        last = vessel.id;
    }
    character_walker_id last_walker{};
    for (const auto& walker : value.character_walkers) {
        if (!walker.id || walker.id <= last_walker || !walker.owner || !in_groups(walker.group_sim_tick, walker.group_sim_physics) ||
            !valid_carrier(walker.carrier, 0) || !unit(walker.reference) || !std::isfinite(walker.yaw) || !std::isfinite(walker.pitch))
            return false;
        for (int i = 0; i < 3; ++i)
            if (!std::isfinite(walker.position[i]) || !std::isfinite(walker.linear_velocity[i]) || !std::isfinite(walker.carrier_position[i]))
                return false;
        last_walker = walker.id;
    }
    cargo_crate_id last_crate{};
    for (const auto& crate : value.cargo_crates) {
        if (!crate.id || crate.id <= last_crate || !in_groups(crate.group_sim_tick, crate.group_sim_physics) || !valid_carrier(crate.carrier, 0) || !unit(crate.rotation) ||
            !unit(crate.carrier_rotation))
            return false;
        for (int i = 0; i < 3; ++i)
            if (!std::isfinite(crate.position[i]) || !std::isfinite(crate.linear_velocity[i]) || !std::isfinite(crate.angular_velocity[i]) || !std::isfinite(crate.carrier_position[i]))
                return false;
        last_crate = crate.id;
    }
    return true;
}

auto interpolate_character_walkers(const vessel_snapshot& previous, const vessel_snapshot& next, double time, std::span<const vessel_state> vessels)
    -> std::vector<character_walker_state> {
    auto        result = next.character_walkers;
    const auto  begin = tick_game_to_seconds(previous.tick), end = tick_game_to_seconds(next.tick);
    const float alpha = end > begin ? static_cast<float>(std::clamp((time - begin) / (end - begin), 0.0, 1.0)) : 1.0f;
    for (auto& walker : result) {
        const auto old = std::ranges::lower_bound(previous.character_walkers, walker.id, {}, &character_walker_state::id);
        if (old != previous.character_walkers.end() && old->id == walker.id && old->carrier == walker.carrier) {
            walker.position         = glm::mix(old->position, walker.position, static_cast<double>(alpha));
            walker.linear_velocity  = glm::mix(old->linear_velocity, walker.linear_velocity, alpha);
            walker.carrier_position = glm::mix(old->carrier_position, walker.carrier_position, alpha);
            if (old->reference_epoch == walker.reference_epoch) {
                walker.yaw   = old->yaw + alpha * std::remainder(walker.yaw - old->yaw, 2 * std::numbers::pi_v<float>);
                walker.pitch = glm::mix(old->pitch, walker.pitch, alpha);
            }
            if (!walker.carrier)
                walker.reference = glm::normalize(glm::slerp(old->reference, walker.reference, alpha));
        }
        if (const auto carrier = std::ranges::find(vessels, walker.carrier, &vessel_state::id); walker.carrier && carrier != vessels.end()) {
            walker.position  = carrier->position + glm::dvec3{carrier->rotation * walker.carrier_position};
            walker.reference = carrier->rotation;
        }
    }
    return result;
}

auto interpolate_cargo_crates(const vessel_snapshot& previous, const vessel_snapshot& next, double time, std::span<const vessel_state> vessels) -> std::vector<cargo_crate_state> {
    auto        result = next.cargo_crates;
    const auto  begin = tick_game_to_seconds(previous.tick), end = tick_game_to_seconds(next.tick);
    const float alpha = end > begin ? static_cast<float>(std::clamp((time - begin) / (end - begin), 0.0, 1.0)) : 1.0f;
    for (auto& crate : result) {
        const auto old = std::ranges::lower_bound(previous.cargo_crates, crate.id, {}, &cargo_crate_state::id);
        if (old != previous.cargo_crates.end() && old->id == crate.id && old->carrier == crate.carrier) {
            crate.position         = glm::mix(old->position, crate.position, static_cast<double>(alpha));
            crate.rotation         = glm::normalize(glm::slerp(old->rotation, crate.rotation, alpha));
            crate.carrier_position = glm::mix(old->carrier_position, crate.carrier_position, alpha);
            crate.carrier_rotation = glm::normalize(glm::slerp(old->carrier_rotation, crate.carrier_rotation, alpha));
        }
        if (const auto carrier = std::ranges::find(vessels, crate.carrier, &vessel_state::id); crate.carrier && carrier != vessels.end()) {
            crate.position = carrier->position + glm::dvec3{carrier->rotation * crate.carrier_position};
            crate.rotation = carrier->rotation * crate.carrier_rotation;
        }
    }
    return result;
}

auto interpolate_vessels(const vessel_snapshot& previous, const vessel_snapshot& next, double time) -> std::vector<vessel_state> {
    // Membership always comes from the latest server snapshot. No extrapolation or client physics.
    auto        result = next.vessels;
    const auto  begin = tick_game_to_seconds(previous.tick), end = tick_game_to_seconds(next.tick);
    const float alpha = end > begin ? static_cast<float>(std::clamp((time - begin) / (end - begin), 0.0, 1.0)) : 1.0f;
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
