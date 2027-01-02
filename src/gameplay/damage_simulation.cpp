#include "gameplay/game_content.hpp"
#include "gameplay/game_state.hpp"

auto game_state::damage_from_impacts() -> void {
    for (auto& tick_group : m_v_group_sim_tick)
        for (auto& physics : tick_group.v_group_sim_physics) {
            if (!physics.world)
                continue;
            const auto impacts = physics.world->take_impacts();
            if (impacts.empty())
                continue;
            const auto                                         key_of = [](handle_rigid_body body) { return (static_cast<uint64_t>(body.index) << 32) | body.generation; };
            std::map<uint64_t, std::pair<vessel_id, uint32_t>> v_bodies;
            for (const auto& [id, vessel] : physics.vessels)
                for (uint32_t b = 0; b < vessel.bodies.count; ++b)
                    v_bodies.emplace(key_of(vessel.body_handle(b)), std::pair{id, b});
            // A hit makes a contact for each pair of pieces touching, so each part takes its worst.
            std::map<std::pair<vessel_id, structure_part_id>, float> v_damage;
            const auto                                               strike = [&](handle_rigid_body body, glm::vec3 point, float speed) {
                const auto found = v_bodies.find(key_of(body));
                if (found == v_bodies.end())
                    return;
                const auto& [id, index]      = found->second;
                const auto&           vessel = physics.vessels.at(id);
                const structure_part* p_hit{};
                float                 nearest = std::numeric_limits<float>::max();
                for (const auto& part : vessel.layout->parts)
                    if (vessel.bodies.body_of(part.id) == index)
                        if (const float distance = part_bounds_distance(part, point); distance < nearest) {
                            nearest = distance;
                            p_hit   = &part;
                        }
                if (!p_hit)
                    return;
                const float rating = part_definition(p_hit->kind).impact_rating;
                if (rating <= 0 || speed <= rating)
                    return;
                const float excess = (speed - rating) / rating;
                auto&       worst  = v_damage[{id, p_hit->id}];
                worst              = std::max(worst, excess * excess);
            };
            for (const auto& impact : impacts) {
                strike(impact.first, impact.first_point, impact.speed);
                strike(impact.second, impact.second_point, impact.speed);
            }
            for (const auto& [where, added] : v_damage)
                if (physics.vessels.contains(where.first))
                    damage_vessel_part(physics, where.first, where.second, added);
        }
}

auto game_state::damage_vessel_part(group_sim_physics& physics, vessel_id id, structure_part_id part, float added) -> void {
    auto&      vessel = physics.vessels.at(id);
    const auto found  = std::ranges::find(vessel.layout->parts, part, &structure_part::id);
    if (found == vessel.layout->parts.end())
        return;
    const float damage = found->damage + added / durability_factor(found->material.qualities);
    if (damage >= 1)
        return destroy_vessel_part(physics, id, part);
    auto layout = std::make_shared<structure_layout>(*vessel.layout);
    ++layout->revision;
    std::ranges::find(layout->parts, part, &structure_part::id)->damage = damage;
    vessel.layout                                                       = std::move(layout);
    refresh_posed_layout(*physics.world, vessel);
}

auto game_state::destroy_vessel_part(group_sim_physics& physics, vessel_id id, structure_part_id part) -> void {
    auto&                   world   = *physics.world;
    auto&                   vessel  = physics.vessels.at(id);
    const auto              faction = vessel.faction;
    std::vector<item_stack> v_spilled;
    glm::dvec3              center{};
    glm::quat               rotation{1, 0, 0, 0};
    const auto              spill = [&](structure_part_id gone) {
        if (vessel.inventories)
            if (const auto* p_entry = find_part_inventories(*vessel.inventories, gone))
                for (const auto& inventory : p_entry->inventories)
                    v_spilled.insert(v_spilled.end(), inventory.content.begin(), inventory.content.end());
    };
    {
        const auto& posed    = *std::ranges::find(vessel.posed->parts, part, &structure_part::id);
        const auto  geometry = part_geometry_of(posed);
        const auto  frame    = world.get_world_transform(vessel.body);
        rotation             = glm::normalize(frame.rotation * posed.rotation);
        center               = frame.position + glm::dvec3{frame.rotation * posed.position + rotation * (0.5f * (geometry->bounds_minimum + geometry->bounds_maximum))};
    }
    spill(part);

    auto pieces = structure_pieces_without(*vessel.layout, part);
    if (pieces.empty()) {
        destroy_vessel_bodies(world, vessel);
        physics.vessels.erase(id);
    } else {
        const auto kept = std::ranges::max_element(pieces, {}, &std::vector<structure_part_id>::size) - pieces.begin();
        for (size_t p = 0; p < pieces.size(); ++p) {
            if (static_cast<ptrdiff_t>(p) == kept)
                continue;
            if (vessel_count() >= engine.vessels || !m_next_vessel) {
                for (const auto gone : pieces[p])
                    spill(gone);
                continue;
            }
            auto layout = structure_subset(*vessel.layout, pieces[p]);
            ++layout.revision;
            const auto       offset = recenter_structure(layout);
            simulated_vessel loose{.faction = faction, .layout = std::make_shared<const structure_layout>(std::move(layout)), .carrier = vessel.carrier};
            if (vessel.inventories) {
                vessel_contents_list moved;
                for (const auto& entry : *vessel.inventories)
                    if (std::ranges::binary_search(pieces[p], entry.part))
                        moved.push_back(entry);
                if (!moved.empty())
                    loose.inventories = std::make_shared<const vessel_contents_list>(std::move(moved));
            }
            for (const auto& [hinge, target] : vessel.hinge_targets)
                if (std::ranges::binary_search(pieces[p], hinge))
                    loose.hinge_targets.emplace(hinge, target);
            // Each body takes the pose and motion of the body its first segment was in.
            const auto                     bodies = map_structure_bodies(*loose.layout);
            std::vector<vessel_body_state> v_states;
            std::vector<uint32_t>          v_from;
            for (uint32_t b = 0; b < bodies.count; ++b) {
                const auto first  = std::ranges::find(bodies.v_bodies, b) - bodies.v_bodies.begin();
                const auto from   = vessel.bodies.body_of(bodies.v_segments[first]);
                const auto pose   = world.get_world_transform(vessel.body_handle(from));
                const auto motion = world.motion(vessel.body_handle(from));
                v_states.push_back({.position = pose.position + glm::dvec3{pose.rotation * offset}, .rotation = pose.rotation, .linear_velocity = glm::vec3{motion.linear_velocity}, .angular_velocity = motion.angular_velocity});
                v_from.push_back(from);
            }
            build_vessel_bodies(world, loose, v_states.front(), std::span{v_states}.subspan(1));
            for (uint32_t b = 0; b < bodies.count; ++b) {
                const auto handle = loose.body_handle(b);
                const auto motion = world.motion(vessel.body_handle(v_from[b]));
                if (!world.wz_dynamic(handle))
                    continue;
                const auto center_of_mass = world.motion(handle).center_of_mass;
                world.set_state(handle, v_states[b].position, v_states[b].rotation, motion.linear_velocity + glm::dvec3{glm::cross(motion.angular_velocity, glm::vec3{center_of_mass - motion.center_of_mass})}, motion.angular_velocity);
            }
            const auto loose_id = m_next_vessel++;
            for (auto& [walker_id, walker] : physics.character_walkers)
                if (walker.seat_vessel == id && std::ranges::binary_search(pieces[p], walker.seat_part))
                    walker.seat_vessel = loose_id;
            physics.vessels.emplace(loose_id, std::move(loose));
        }

        auto& remaining = physics.vessels.at(id);
        auto  layout    = std::make_shared<structure_layout>(structure_subset(*remaining.layout, pieces[kept]));
        ++layout->revision;
        const auto still = [&](structure_part_id value) { return std::ranges::binary_search(pieces[kept], value); };
        if (remaining.inventories) {
            vessel_contents_list left;
            for (const auto& entry : *remaining.inventories)
                if (still(entry.part))
                    left.push_back(entry);
            remaining.inventories = left.empty() ? nullptr : std::make_shared<const vessel_contents_list>(std::move(left));
            ++remaining.inventory_revision;
        }
        std::erase_if(remaining.hinge_targets, [&](const auto& entry) { return !still(entry.first); });
        std::erase_if(remaining.drill_progress, [&](const auto& entry) { return !still(entry.first); });
        const auto fallback = remaining.bodies.body_of(pieces[kept].front());
        const auto offset   = recenter_structure(*layout);
        relayout_vessel(world, remaining, std::move(layout), fallback, offset);
    }
    if (!v_spilled.empty())
        lay_loose_items(physics, faction, center, rotation, std::move(v_spilled));
}

auto game_state::wz_repairable(const group_sim_physics& physics, const repaired_part& target, glm::dvec3 point, double reach) -> bool {
    const auto found = physics.vessels.find(target.vessel);
    if (found == physics.vessels.end())
        return false;
    const auto& posed = *found->second.posed;
    const auto  part  = std::ranges::find(posed.parts, target.part, &structure_part::id);
    if (part == posed.parts.end() || part->damage <= 0)
        return false;
    const auto frame = physics.world->get_world_transform(found->second.body);
    return part_bounds_distance(*part, glm::conjugate(frame.rotation) * glm::vec3{point - frame.position}) <= reach;
}

auto game_state::repair_part(group_sim_physics& physics, const repaired_part& target, const repairing_module& hammer) -> bool {
    auto& vessel = physics.vessels.at(target.vessel);
    auto  layout = std::make_shared<structure_layout>(*vessel.layout);
    ++layout->revision;
    auto& part         = *std::ranges::find(layout->parts, target.part, &structure_part::id);
    part.damage        = std::max(0.0f, part.damage - hammer.repair_per_stroke);
    const bool wz_left = part.damage > 0;
    vessel.layout      = std::move(layout);
    refresh_posed_layout(*physics.world, vessel);
    return wz_left;
}
