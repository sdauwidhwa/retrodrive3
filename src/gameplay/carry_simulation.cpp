#include "gameplay/game_state.hpp"
#include "perf/zone_marker.hpp"

namespace {
struct influence {
    glm::dvec3 origin{};
    glm::quat  rotation{1, 0, 0, 0};
    glm::vec3  lo{}, hi{};
    float      volume{};
};

auto influence_of(const physics_world& world, handle_rigid_body body, const structure_rigid_group& group) -> influence {
    const auto pose    = world.get_world_transform(body);
    auto [lo, hi]      = structure_bounds(group);
    lo                -= k_influence_margin;
    hi                += k_influence_margin;
    const auto extent  = hi - lo;
    return {pose.position, pose.rotation, lo, hi, extent.x * extent.y * extent.z};
}

auto contains(const influence& value, const glm::dvec3& point, float margin) -> bool {
    const auto local = glm::conjugate(value.rotation) * glm::vec3{point - value.origin};
    return glm::all(glm::greaterThanEqual(local, value.lo - margin)) && glm::all(glm::lessThanEqual(local, value.hi + margin));
}

struct carrier_acceleration {
    glm::vec3 linear{}, angular{};
    bool      done{};
};
}

auto game_state::tick_game_physics(group_sim_tick& tick_group, group_sim_physics& physics) -> void {
    perf_zone_cpu zone("tick_game_physics");
    if (!physics.world)
        return;
    const auto tick = tick_group.tick + 1;
    follow_physics_origin(physics);
    for (auto& [id, vessel] : physics.vessels) {
        {
            std::scoped_lock lock(m_command_mutex);
            if (!m_players.contains(vessel.owner))
                vessel.throttle = 0;
        }
        vessel.known_force = vessel.known_torque = {};
        if (tick < vessel.control_until && vessel.throttle > 0) {
            for (const auto& part : vessel.group->parts) {
                const auto& def = part_definition(part.kind);
                if (def.thrust == glm::vec3{})
                    continue;
                const auto [force, torque]  = physics.world->local_force_and_torque(vessel.body, part.rotation * def.thrust * vessel.throttle, part.position + part.rotation * def.application_point);
                vessel.known_force         += force;
                vessel.known_torque        += torque;
            }
            physics.world->add_force_and_torque(vessel.body, vessel.known_force, vessel.known_torque);
        }
    }
    update_carriers(physics);
    control_character_walkers(physics, tick);
    apply_carry(physics);
    physics.world->step(k_tick_game_seconds);
}

// The origin follows the group's mass-weighted motion, so Jolt keeps small velocities and positions.
auto game_state::follow_physics_origin(group_sim_physics& physics) -> void {
    auto&      world = *physics.world;
    double     mass_sum{};
    glm::dvec3 momentum{}, moment{};
    const auto add = [&](handle_rigid_body body) {
        const auto motion = world.motion(body);
        if (motion.inverse_mass <= 0)
            return;
        const double mass  = 1.0 / motion.inverse_mass;
        mass_sum          += mass;
        momentum          += mass * motion.linear_velocity;
        moment            += mass * (motion.center_of_mass - world.world_origin());
    };
    for (const auto& [id, vessel] : physics.vessels)
        add(vessel.body);
    for (const auto& [id, walker] : physics.character_walkers)
        add(walker.body);
    for (const auto& [id, crate] : physics.cargo_crates)
        add(crate.body);
    if (mass_sum <= 0)
        return;
    const auto velocity = momentum / mass_sum;
    if (glm::length(velocity - world.origin_velocity()) > k_origin_velocity_slack)
        world.set_origin_velocity(velocity);
    const auto offset = moment / mass_sum;
    if (glm::length(offset) > k_origin_position_slack)
        world.rebase_world_origin(world.world_origin() + offset);
}

// Membership uses last tick's carriers, so the result does not depend on processing order. A
// vessel can only be carried by a vessel with a larger influence, which rules out cycles.
auto game_state::update_carriers(group_sim_physics& physics) -> void {
    auto&                          world = *physics.world;
    std::map<vessel_id, influence> influences;
    for (const auto& [id, vessel] : physics.vessels)
        influences[id] = influence_of(world, vessel.body, *vessel.group);
    const auto nested_in = [&](vessel_id start, vessel_id target) {
        for (size_t depth = 0; start && depth <= physics.vessels.size(); ++depth) {
            if (start == target)
                return true;
            const auto found = physics.vessels.find(start);
            start            = found == physics.vessels.end() ? 0 : found->second.carrier;
        }
        return false;
    };
    const auto choose = [&](vessel_id current, const glm::dvec3& point, vessel_id self, float self_volume) -> vessel_id {
        const auto eligible = [&](vessel_id id) { return id != self && influences.at(id).volume > self_volume; };
        const bool keep     = current && influences.contains(current) && eligible(current) && contains(influences.at(current), point, k_influence_exit_margin);
        vessel_id  best{};
        float      best_volume = std::numeric_limits<float>::max();
        for (const auto& [id, value] : influences) {
            if (!eligible(id) || !contains(value, point, 0))
                continue;
            if (keep && (id == current || !nested_in(physics.vessels.at(id).carrier, current)))
                continue;
            if (value.volume < best_volume) {
                best        = id;
                best_volume = value.volume;
            }
        }
        return best ? best : keep ? current
                                  : 0;
    };
    std::map<vessel_id, vessel_id> vessel_carriers;
    for (const auto& [id, vessel] : physics.vessels)
        vessel_carriers[id] = choose(vessel.carrier, world.motion(vessel.body).center_of_mass, id, influences.at(id).volume);
    std::map<character_walker_id, vessel_id> walker_carriers;
    for (const auto& [id, walker] : physics.character_walkers)
        walker_carriers[id] = choose(walker.carrier, world.get_world_transform(walker.body).position, 0, 0);
    constexpr float                     crate_volume = 8 * k_cargo_crate_half_extent * k_cargo_crate_half_extent * k_cargo_crate_half_extent;
    std::map<cargo_crate_id, vessel_id> crate_carriers;
    for (const auto& [id, crate] : physics.cargo_crates)
        crate_carriers[id] = choose(crate.carrier, world.motion(crate.body).center_of_mass, 0, crate_volume);
    for (auto& [id, vessel] : physics.vessels)
        vessel.carrier = vessel_carriers.at(id);
    for (auto& [id, crate] : physics.cargo_crates)
        crate.carrier = crate_carriers.at(id);
    for (auto& [id, walker] : physics.character_walkers) {
        const auto carrier = walker_carriers.at(id);
        if (carrier == walker.carrier)
            continue;
        // Re-express the look in the new frame; a freed walker keeps its last frame.
        const auto old_reference = character_walker_reference(physics, walker);
        walker.carrier           = carrier;
        if (!carrier)
            walker.reference = old_reference;
        const auto forward = glm::conjugate(character_walker_reference(physics, walker)) * (old_reference * glm::vec3{std::sin(walker.yaw), 0, std::cos(walker.yaw)});
        if (forward.x * forward.x + forward.z * forward.z > 1e-6f)
            walker.yaw = std::atan2(forward.x, forward.z);
        ++walker.reference_epoch;
    }
}

// The smallest influence holding the point, as a new actor's first carrier.
auto game_state::carrier_at(const group_sim_physics& physics, const glm::dvec3& point) const -> vessel_id {
    vessel_id best{};
    float     best_volume = std::numeric_limits<float>::max();
    for (const auto& [id, vessel] : physics.vessels)
        if (const auto value = influence_of(*physics.world, vessel.body, *vessel.group); contains(value, point, 0) && value.volume < best_volume) {
            best        = id;
            best_volume = value.volume;
        }
    return best;
}

// Carried actors follow their carrier's controlled motion: its thrust (not contacts), rotation and
// the carrier's own carry, plus local gravity. See docs/simulation.md.
auto game_state::apply_carry(group_sim_physics& physics) -> void {
    auto&                                                 world = *physics.world;
    std::map<vessel_id, physics_world::rigid_body_motion> motions;
    std::map<vessel_id, glm::quat>                        rotations;
    std::map<vessel_id, carrier_acceleration>             accelerations;
    for (const auto& [id, vessel] : physics.vessels) {
        motions[id]   = world.motion(vessel.body);
        rotations[id] = world.get_world_transform(vessel.body).rotation;
    }
    const auto carry = [&](this const auto& self, vessel_id carrier, const glm::dvec3& point, const glm::dvec3& velocity) -> std::pair<glm::vec3, glm::vec3> {
        const auto& motion        = motions.at(carrier);
        auto&       carrier_frame = accelerations[carrier];
        if (!carrier_frame.done) {
            const auto& vessel    = physics.vessels.at(carrier);
            carrier_frame.linear  = vessel.known_force * motion.inverse_mass;
            carrier_frame.angular = motion.inverse_inertia * vessel.known_torque;
            if (vessel.carrier) {
                const auto [linear, angular]  = self(vessel.carrier, motion.center_of_mass, motion.linear_velocity);
                carrier_frame.linear         += linear;
                carrier_frame.angular        += angular;
            }
            carrier_frame.done = true;
        }
        const glm::vec3 r        = point - motion.center_of_mass;
        const glm::vec3 w        = motion.angular_velocity;
        const glm::vec3 relative = glm::vec3{velocity - motion.linear_velocity} - glm::cross(w, r);
        const glm::vec3 linear   = carrier_frame.linear + glm::cross(carrier_frame.angular, r) + glm::cross(w, glm::cross(w, r)) + 2.0f * glm::cross(w, relative) +
                                   rotations.at(carrier) * glm::vec3{0, -k_local_gravity, 0};
        return {linear, carrier_frame.angular};
    };
    // Local gravity pulls the carrier back, so an actor resting on the deck exerts no net force.
    const auto react = [&](vessel_id carrier, const physics_world::rigid_body_motion& actor) {
        if (actor.inverse_mass <= 0)
            return;
        const auto& motion = motions.at(carrier);
        const auto  force  = rotations.at(carrier) * glm::vec3{0, k_local_gravity / actor.inverse_mass, 0};
        world.add_force_and_torque(physics.vessels.at(carrier).body, force, glm::cross(glm::vec3{actor.center_of_mass - motion.center_of_mass}, force));
    };
    for (const auto& [id, vessel] : physics.vessels) {
        if (!vessel.carrier)
            continue;
        const auto& motion           = motions.at(id);
        const auto [linear, angular] = carry(vessel.carrier, motion.center_of_mass, motion.linear_velocity);
        world.add_velocity(vessel.body, linear * k_tick_game_seconds, angular * k_tick_game_seconds);
        react(vessel.carrier, motion);
    }
    for (const auto& [id, crate] : physics.cargo_crates) {
        if (!crate.carrier)
            continue;
        const auto motion            = world.motion(crate.body);
        const auto [linear, angular] = carry(crate.carrier, motion.center_of_mass, motion.linear_velocity);
        world.add_velocity(crate.body, linear * k_tick_game_seconds, angular * k_tick_game_seconds);
        react(crate.carrier, motion);
    }
    for (const auto& [id, walker] : physics.character_walkers) {
        if (!walker.carrier)
            continue;
        const auto motion = world.motion(walker.body);
        world.add_velocity(walker.body, carry(walker.carrier, motion.center_of_mass, motion.linear_velocity).first * k_tick_game_seconds, {});
        react(walker.carrier, motion);
    }
}
