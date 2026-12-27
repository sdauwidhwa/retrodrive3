#include "gameplay/vessel.hpp"
#include "utils/deterministic_math.hpp"

auto valid_vessel_snapshot(const vessel_snapshot& value) noexcept -> bool {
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
    const auto valid_carrier = [&](vessel_id carrier, vessel_id self, uint32_t body = 0) {
        const auto found = std::ranges::lower_bound(value.vessels, carrier, {}, &vessel_state::id);
        return !carrier ? !body : carrier != self && found != value.vessels.end() && found->id == carrier && body <= found->bodies.size();
    };
    const auto unit = [](glm::quat q) { return std::isfinite(glm::dot(q, q)) && std::abs(glm::dot(q, q) - 1) <= 0.001f; };
    vessel_id  last{};
    for (const auto& vessel : value.vessels) {
        if (!in_groups(vessel.group_sim_tick, vessel.group_sim_physics) || !valid_carrier(vessel.carrier, vessel.id))
            return false;
        if (!vessel.id || vessel.id <= last || !vessel.faction || !vessel.layout_revision || !std::isfinite(glm::dot(vessel.rotation, vessel.rotation)) ||
            std::abs(glm::dot(vessel.rotation, vessel.rotation) - 1) > 0.001f)
            return false;
        for (int i = 0; i < 3; ++i)
            if (!std::isfinite(vessel.position[i]) || !std::isfinite(vessel.linear_velocity[i]) || !std::isfinite(vessel.angular_velocity[i]))
                return false;
        for (const auto& body : vessel.bodies)
            if (!unit(body.rotation) || !std::isfinite(glm::length(body.position)) || !std::isfinite(glm::length(body.linear_velocity) + glm::length(body.angular_velocity)))
                return false;
        if (std::ranges::any_of(vessel.hinges, [](const auto& hinge) { return !std::isfinite(hinge.target); }) ||
            std::ranges::adjacent_find(vessel.hinges, std::greater_equal{}, &vessel_hinge_state::part) != vessel.hinges.end())
            return false;
        last = vessel.id;
    }
    character_walker_id last_walker{};
    for (const auto& walker : value.character_walkers) {
        if (!walker.id || walker.id <= last_walker || !walker.faction || !in_groups(walker.group_sim_tick, walker.group_sim_physics) ||
            !valid_carrier(walker.carrier, 0, walker.carrier_body) || !unit(walker.reference) || !unit(walker.look) || !unit(walker.stance) || !std::isfinite(glm::length(walker.gravity)))
            return false;
        for (int i = 0; i < 3; ++i)
            if (!std::isfinite(walker.position[i]) || !std::isfinite(walker.linear_velocity[i]) || !std::isfinite(walker.carrier_position[i]))
                return false;
        last_walker = walker.id;
    }
    cargo_crate_id last_crate{};
    for (const auto& crate : value.cargo_crates) {
        if (!crate.id || crate.id <= last_crate || !in_groups(crate.group_sim_tick, crate.group_sim_physics) || !valid_carrier(crate.carrier, 0, crate.carrier_body) || !unit(crate.rotation) ||
            !unit(crate.carrier_rotation))
            return false;
        for (int i = 0; i < 3; ++i)
            if (!std::isfinite(crate.position[i]) || !std::isfinite(crate.linear_velocity[i]) || !std::isfinite(crate.angular_velocity[i]) || !std::isfinite(crate.carrier_position[i]))
                return false;
        last_crate = crate.id;
    }
    return true;
}

auto vessel_body_frame(const vessel_state& vessel, uint32_t body) -> std::pair<glm::dvec3, glm::quat> {
    if (!body)
        return {vessel.position, vessel.rotation};
    return {vessel.bodies.at(body - 1).position, vessel.bodies.at(body - 1).rotation};
}

auto interpolate_character_walkers(const vessel_snapshot& previous, const vessel_snapshot& next, double time, std::span<const vessel_state> vessels, const world_engine_settings& engine)
    -> std::vector<character_walker_state> {
    auto        result = next.character_walkers;
    const auto  begin = engine.ticks_to_seconds(previous.tick), end = engine.ticks_to_seconds(next.tick);
    const float alpha = end > begin ? static_cast<float>(std::clamp((time - begin) / (end - begin), 0.0, 1.0)) : 1.0f;
    for (auto& walker : result) {
        const auto old = std::ranges::lower_bound(previous.character_walkers, walker.id, {}, &character_walker_state::id);
        if (old != previous.character_walkers.end() && old->id == walker.id && old->carrier == walker.carrier && old->carrier_body == walker.carrier_body) {
            walker.position         = glm::mix(old->position, walker.position, static_cast<double>(alpha));
            walker.linear_velocity  = glm::mix(old->linear_velocity, walker.linear_velocity, alpha);
            walker.carrier_position = glm::mix(old->carrier_position, walker.carrier_position, alpha);
            if (old->reference_epoch == walker.reference_epoch) {
                walker.look   = glm::normalize(deterministic_math::slerp(old->look, walker.look, alpha));
                walker.stance = glm::normalize(deterministic_math::slerp(old->stance, walker.stance, alpha));
            }
            if (!walker.carrier)
                walker.reference = glm::normalize(deterministic_math::slerp(old->reference, walker.reference, alpha));
        }
        if (const auto carrier = std::ranges::find(vessels, walker.carrier, &vessel_state::id); walker.carrier && carrier != vessels.end() && walker.carrier_body <= carrier->bodies.size()) {
            const auto [position, rotation] = vessel_body_frame(*carrier, walker.carrier_body);
            walker.position                 = position + glm::dvec3{rotation * walker.carrier_position};
            walker.reference                = rotation;
        }
    }
    return result;
}

auto interpolate_cargo_crates(const vessel_snapshot& previous, const vessel_snapshot& next, double time, std::span<const vessel_state> vessels, const world_engine_settings& engine) -> std::vector<cargo_crate_state> {
    auto        result = next.cargo_crates;
    const auto  begin = engine.ticks_to_seconds(previous.tick), end = engine.ticks_to_seconds(next.tick);
    const float alpha = end > begin ? static_cast<float>(std::clamp((time - begin) / (end - begin), 0.0, 1.0)) : 1.0f;
    for (auto& crate : result) {
        const auto old = std::ranges::lower_bound(previous.cargo_crates, crate.id, {}, &cargo_crate_state::id);
        if (old != previous.cargo_crates.end() && old->id == crate.id && old->carrier == crate.carrier && old->carrier_body == crate.carrier_body) {
            crate.position         = glm::mix(old->position, crate.position, static_cast<double>(alpha));
            crate.rotation         = glm::normalize(deterministic_math::slerp(old->rotation, crate.rotation, alpha));
            crate.carrier_position = glm::mix(old->carrier_position, crate.carrier_position, alpha);
            crate.carrier_rotation = glm::normalize(deterministic_math::slerp(old->carrier_rotation, crate.carrier_rotation, alpha));
        }
        if (const auto carrier = std::ranges::find(vessels, crate.carrier, &vessel_state::id); crate.carrier && carrier != vessels.end() && crate.carrier_body <= carrier->bodies.size()) {
            const auto [position, rotation] = vessel_body_frame(*carrier, crate.carrier_body);
            crate.position                  = position + glm::dvec3{rotation * crate.carrier_position};
            crate.rotation                  = rotation * crate.carrier_rotation;
        }
    }
    return result;
}

auto interpolate_vessels(const vessel_snapshot& previous, const vessel_snapshot& next, double time, const world_engine_settings& engine) -> std::vector<vessel_state> {
    // Membership always comes from the latest server snapshot. No extrapolation or client physics.
    auto        result = next.vessels;
    const auto  begin = engine.ticks_to_seconds(previous.tick), end = engine.ticks_to_seconds(next.tick);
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
        vessel.rotation         = glm::normalize(deterministic_math::slerp(old.rotation, vessel.rotation, alpha));
        vessel.linear_velocity  = glm::mix(old.linear_velocity, vessel.linear_velocity, alpha);
        vessel.angular_velocity = glm::mix(old.angular_velocity, vessel.angular_velocity, alpha);
        if (old.bodies.size() == vessel.bodies.size())
            for (size_t b = 0; b < vessel.bodies.size(); ++b) {
                vessel.bodies[b].position = glm::mix(old.bodies[b].position, vessel.bodies[b].position, static_cast<double>(alpha));
                vessel.bodies[b].rotation = glm::normalize(deterministic_math::slerp(old.bodies[b].rotation, vessel.bodies[b].rotation, alpha));
            }
    }
    for (auto& vessel : result)
        vessel.posed = vessel_posed_layout(vessel);
    return result;
}

auto find_part_inventories(const vessel_contents_list& contents, structure_part_id part) -> const part_inventories* {
    const auto found = std::ranges::lower_bound(contents, part, {}, &part_inventories::part);
    return found != contents.end() && found->part == part ? &*found : nullptr;
}

auto valid_vessel_contents(const structure_layout& layout, const vessel_contents_list& contents, item_id next_item, std::vector<item_id>& ids) -> bool {
    for (size_t i = 0; i < contents.size(); ++i) {
        const auto part = std::ranges::lower_bound(layout.parts, contents[i].part, {}, &structure_part::id);
        if ((i && contents[i - 1].part >= contents[i].part) || part == layout.parts.end() || part->id != contents[i].part ||
            !valid_inventories(part_inventory_definitions(part->kind), contents[i].inventories, next_item, ids))
            return false;
    }
    return true;
}

auto vessel_posed_layout(const vessel_state& vessel) -> std::shared_ptr<const structure_layout> {
    if (!vessel.layout || vessel.bodies.empty())
        return vessel.layout;
    const auto bodies = map_structure_bodies(*vessel.layout);
    if (bodies.count != vessel.bodies.size() + 1)
        return vessel.layout;
    const auto                       inverse = glm::conjugate(vessel.rotation);
    std::vector<structure_body_pose> poses{{}};
    for (const auto& body : vessel.bodies)
        poses.push_back({inverse * glm::vec3{body.position - vessel.position}, glm::normalize(inverse * body.rotation)});
    return std::make_shared<const structure_layout>(posed_layout(*vessel.layout, bodies, poses));
}
