#include "gameplay/game_state.hpp"
#include "gameplay/wind.hpp"
#include "perf/zone_marker.hpp"

namespace {
constexpr float k_support_margin = 0.05f;

struct carrier_acceleration {
    glm::vec3 linear{}, angular{};
    bool      done{};
};
}

auto game_state::wz_manned(const group_sim_physics& physics, vessel_id vessel, structure_part_id part) const -> bool {
    return std::ranges::any_of(physics.character_walkers, [&](const auto& item) { return item.second.seat_vessel == vessel && item.second.seat_part == part && wz_operating_seat(item.second); });
}

auto game_state::tick_game_physics(group_sim_tick& tick_group, group_sim_physics& physics) -> void {
    perf_zone_cpu zone("tick_game_physics");
    if (!physics.world)
        return;
    const auto tick = tick_group.tick + 1;
    update_terrain_colliders(physics, tick);
    follow_physics_origin(physics);
    for (auto& [id, vessel] : physics.vessels) {
        bool wz_attended{};
        {
            std::scoped_lock lock(m_command_mutex);
            wz_attended = wz_faction_attended(vessel.faction);
        }
        update_parked(physics, vessel);
        vessel.known_force = {};
        vessel.v_known_torques.assign(vessel.bodies.count, {});
        vessel_force_sum sum{.v_forces = std::vector<glm::vec3>(vessel.bodies.count), .v_pushed = std::vector<uint8_t>(vessel.bodies.count)};
        // Engines idle while no player of the faction is connected; the throttle keeps its setting.
        if (wz_attended && vessel.commands.throttle > 0) {
            std::optional<double> air;
            for (const auto& part : vessel.layout->parts) {
                const auto* p_thruster = find_module<thruster_module>(part_definition(part.kind));
                if (!p_thruster || p_thruster->force == glm::vec3{} || (p_thruster->wz_operated && !wz_manned(physics, id, part.id)))
                    continue;
                float scale = vessel.commands.throttle * power_factor(part.material.qualities);
                if (p_thruster->wz_air_breathing) {
                    if (!air)
                        air = terrain_system::environment_at(m_terrain_world.seed(), physics.world->get_world_transform(vessel.body).position).air_density;
                    scale *= static_cast<float>(*air / terrain_system::k_sea_level_air_density);
                }
                const auto index = vessel.bodies.body_of(part.id);
                const auto body  = vessel.body_handle(index);
                const auto point = part.position + part.rotation * p_thruster->application_point;
                if (p_thruster->zero_thrust_airspeed > 0) {
                    const auto pose      = physics.world->get_world_transform(body);
                    const auto motion    = physics.world->motion(body);
                    const auto offset    = glm::vec3{pose.position + glm::dvec3{pose.rotation * point} - motion.center_of_mass};
                    const auto place     = motion.center_of_mass + glm::dvec3{offset};
                    const auto wind      = vessel.wz_parked ? glm::vec3{} : wind_at(m_terrain_world.seed(), place, terrain_system::environment_at(m_terrain_world.seed(), place));
                    const auto velocity  = glm::vec3{motion.linear_velocity} + glm::cross(motion.angular_velocity, offset) - wind;
                    const auto airspeed  = glm::dot(velocity, pose.rotation * part.rotation * glm::normalize(p_thruster->force));
                    scale               *= std::clamp(1 - airspeed / p_thruster->zero_thrust_airspeed, 0.0f, 1.0f);
                }
                push_vessel_force(*physics.world, vessel, sum, index, part.rotation * p_thruster->force * scale, point);
            }
            // Every body, as before air forces: a force of zero still wakes a body.
            std::ranges::fill(sum.v_pushed, 1);
        }
        refresh_transmissions(vessel);
        push_shaft_propellers(physics, vessel, sum);
        apply_air_forces(physics, id, vessel, sum);
        for (uint32_t index = 0; index < vessel.bodies.count; ++index)
            if (sum.v_pushed[index])
                physics.world->add_force_and_torque(vessel.body_handle(index), sum.v_forces[index], vessel.v_known_torques[index]);
    }
    update_carriers(physics);
    apply_terrain_gravity(physics);
    control_character_walkers(physics, tick);
    step_shafts(physics);
    apply_carry(physics);
    physics.world->step(engine.tick_seconds());
    for (auto& [id, vessel] : physics.vessels)
        refresh_posed_layout(*physics.world, vessel);
}

auto game_state::update_parked(const group_sim_physics& physics, simulated_vessel& vessel) const -> void {
    const auto& world    = *physics.world;
    const auto  grounded = [&](handle_rigid_body body) { return physics.wz_static_colliders() && world.wz_touching_static(body, k_support_margin); };
    vessel.wz_on_ground  = grounded(vessel.body);
    vessel.wz_parked     = vessel.wz_on_ground || vessel.carrier.vessel || !world.wz_active(vessel.body) || std::ranges::contains(vessel.bodies.v_fixed, true) || std::ranges::any_of(vessel.v_other_bodies, grounded);
}

// The origin follows the group's mass-weighted motion, so Jolt keeps small velocities and positions.
// Near terrain colliders only its position follows.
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
    for (const auto& [id, vessel] : physics.vessels) {
        add(vessel.body);
        for (const auto body : vessel.v_other_bodies)
            add(body);
    }
    for (const auto& [id, walker] : physics.character_walkers)
        add(walker.body);
    if (mass_sum <= 0)
        return;
    const auto velocity = !physics.wz_static_colliders() ? momentum / mass_sum : glm::dvec3{};
    if (glm::length(velocity - world.origin_velocity()) > k_origin_velocity_slack)
        world.set_origin_velocity(velocity);
    const auto offset = moment / mass_sum;
    if (glm::length(offset) > k_origin_position_slack)
        world.rebase_world_origin(world.world_origin() + offset);
}

// Every compartment of every vessel, in vessel, part and compartment order, posed by its body.
auto game_state::placed_compartments(const group_sim_physics& physics) -> std::vector<placed_compartment> {
    std::vector<placed_compartment> placed;
    for (const auto& [id, vessel] : physics.vessels)
        for (const auto& part : vessel.layout->parts) {
            const auto geometry = part_geometry_of(part);
            for (uint16_t i = 0; i < geometry->compartments.size(); ++i) {
                const auto& box  = geometry->compartments[i];
                const auto  pose = physics.world->get_world_transform(vessel.body_handle(vessel.bodies.body_of({part.id, box.segment})));
                placed.push_back({
                    .carrier      = {id, part.id, i},
                    .center       = pose.position + glm::dvec3{pose.rotation * (part.position + part.rotation * box.center)},
                    .rotation     = glm::normalize(pose.rotation * part.rotation * box.rotation),
                    .half_extents = box.half_extents,
                    .volume       = 8 * box.half_extents.x * box.half_extents.y * box.half_extents.z,
                });
            }
        }
    return placed;
}

auto game_state::read_carrier(const group_sim_physics& physics, const actor_carrier& carrier, const glm::dvec3& point) const -> std::optional<carrier_reading> {
    const auto found = physics.vessels.find(carrier.vessel);
    if (!carrier.vessel || found == physics.vessels.end())
        return std::nullopt;
    const auto& vessel = found->second;
    const auto  part   = std::ranges::lower_bound(vessel.layout->parts, carrier.part, {}, &structure_part::id);
    if (part == vessel.layout->parts.end() || part->id != carrier.part)
        return std::nullopt;
    // On a seat outside every compartment the actor is held, and feels what terrain gravity the
    // vessel does not pass on.
    if (carrier.compartment == actor_carrier::k_seat) {
        const auto index = vessel.bodies.body_of(part->id);
        return carrier_reading{vessel.body_handle(index), index, glm::vec3{terrain_system::environment_at(m_terrain_world.seed(), point).gravity} - vessel.terrain_gravity};
    }
    const auto geometry = part_geometry_of(*part);
    if (carrier.compartment >= geometry->compartments.size())
        return std::nullopt;
    const auto& box   = geometry->compartments[carrier.compartment];
    const auto  index = vessel.bodies.body_of({part->id, box.segment});
    const auto  body  = vessel.body_handle(index);
    return carrier_reading{
        body,
        index,
        physics.world->get_world_transform(body).rotation * part->rotation * box.rotation * glm::vec3{0, -k_local_gravity, 0}
    };
}

// Membership uses last tick's carriers, so the result does not depend on processing order. A
// vessel can only be carried by a compartment larger than its structure bounds, which rules out
// cycles.
auto game_state::update_carriers(group_sim_physics& physics) -> void {
    auto&                      world        = *physics.world;
    const auto                 compartments = placed_compartments(physics);
    std::map<vessel_id, float> v_volumes;
    for (const auto& [id, vessel] : physics.vessels) {
        const auto [lo, hi] = structure_bounds(*vessel.layout);
        const auto extent   = hi - lo;
        v_volumes[id]       = extent.x * extent.y * extent.z;
    }
    const auto nested_in = [&](vessel_id start, vessel_id target) {
        for (size_t depth = 0; start && depth <= physics.vessels.size(); ++depth) {
            if (start == target)
                return true;
            const auto found = physics.vessels.find(start);
            start            = found == physics.vessels.end() ? 0 : found->second.carrier.vessel;
        }
        return false;
    };
    const auto choose = [&](const actor_carrier& current, const glm::dvec3& point, vessel_id self, float self_volume) -> actor_carrier {
        const auto                eligible = [&](const placed_compartment& compartment) { return compartment.carrier.vessel != self && compartment.volume > self_volume; };
        const auto                kept     = std::ranges::find(compartments, current, &placed_compartment::carrier);
        const bool                keep     = current.vessel && kept != compartments.end() && eligible(*kept) && kept->contains(point, k_compartment_exit_margin);
        const placed_compartment* p_best   = nullptr;
        for (const auto& compartment : compartments) {
            if (!eligible(compartment) || !compartment.contains(point, 0))
                continue;
            if (keep && (compartment.carrier.vessel == current.vessel || !nested_in(physics.vessels.at(compartment.carrier.vessel).carrier.vessel, current.vessel)))
                continue;
            if (!p_best || compartment.volume < p_best->volume)
                p_best = &compartment;
        }
        return p_best ? p_best->carrier : keep ? current
                                               : actor_carrier{};
    };
    std::map<vessel_id, actor_carrier> vessel_carriers;
    for (const auto& [id, vessel] : physics.vessels)
        vessel_carriers[id] = choose(vessel.carrier, world.motion(vessel.body).center_of_mass, id, v_volumes.at(id));
    std::map<character_walker_id, actor_carrier> walker_carriers;
    for (const auto& [id, walker] : physics.character_walkers) {
        auto                carrier = choose(walker.carrier, world.get_world_transform(walker.body).position, 0, 0);
        const actor_carrier seat{walker.seat_vessel, walker.seat_part, actor_carrier::k_seat};
        if (!carrier.vessel && walker.seat_vessel && wz_operating_seat(walker) && read_carrier(physics, seat, world.get_world_transform(walker.body).position))
            carrier = seat;
        walker_carriers[id] = carrier;
    }
    // Leaving every compartment pays what local gravity gave the actor to the body it leaves, so
    // momentum is kept by actors that pass through without landing.
    const auto release = [&](const actor_carrier& old, const actor_carrier& carrier, handle_rigid_body body, float& debt) {
        if (carrier.vessel)
            return;
        const auto center = world.motion(body).center_of_mass;
        if (const auto reading = read_carrier(physics, old, center); debt > 0 && reading && glm::length(reading->gravity) > 0) {
            const auto force = -glm::normalize(reading->gravity) * (debt / engine.tick_seconds());
            world.add_force_and_torque(reading->body, force, glm::cross(glm::vec3{center - world.motion(reading->body).center_of_mass}, force));
        }
        debt = 0;
    };
    for (auto& [id, vessel] : physics.vessels) {
        release(vessel.carrier, vessel_carriers.at(id), vessel.body, vessel.support_debt);
        vessel.carrier = vessel_carriers.at(id);
    }
    for (auto& [id, walker] : physics.character_walkers) {
        const auto carrier = walker_carriers.at(id);
        release(walker.carrier, carrier, walker.body, walker.support_debt);
        if (carrier == walker.carrier)
            continue;
        // Re-express the look when its frame moves to another body, so the world view does not move.
        const auto position = world.get_world_transform(walker.body).position;
        const auto old      = read_carrier(physics, walker.carrier, position);
        const auto look     = character_walker_reference(physics, walker) * walker.look;
        walker.carrier      = carrier;
        if (const auto now = read_carrier(physics, carrier, position); old && now && old->body == now->body)
            continue;
        walker.look = glm::normalize(glm::conjugate(character_walker_reference(physics, walker)) * look);
        ++walker.reference_epoch;
    }
}

// The smallest compartment holding the point, as a new actor's first carrier.
auto game_state::carrier_at(const group_sim_physics& physics, const glm::dvec3& point) const -> actor_carrier {
    const placed_compartment* p_best       = nullptr;
    const auto                compartments = placed_compartments(physics);
    for (const auto& compartment : compartments)
        if (compartment.contains(point, 0) && (!p_best || compartment.volume < p_best->volume))
            p_best = &compartment;
    return p_best ? p_best->carrier : actor_carrier{};
}

// Terrain gravity reaches uncarried bodies directly; sleeping ones keep resting. A vessel passes its
// share to the actors it carries, except while it rests on terrain: the ground holds it then, and
// its actors feel only its local gravity.
auto game_state::apply_terrain_gravity(group_sim_physics& physics) -> void {
    auto&      world = *physics.world;
    const auto pull  = [&](handle_rigid_body body) -> glm::vec3 {
        if (!world.wz_active(body))
            return {};
        const glm::vec3 gravity{terrain_system::environment_at(m_terrain_world.seed(), world.motion(body).center_of_mass).gravity};
        world.add_velocity(body, gravity * engine.tick_seconds(), {});
        return gravity;
    };
    for (auto& [id, vessel] : physics.vessels) {
        vessel.terrain_gravity = {};
        if (vessel.carrier.vessel)
            continue;
        const auto gravity = pull(vessel.body);
        for (const auto body : vessel.v_other_bodies)
            pull(body);
        if (!vessel.wz_on_ground)
            vessel.terrain_gravity = gravity;
    }
    for (auto& [id, walker] : physics.character_walkers)
        if (!walker.carrier.vessel)
            pull(walker.body);
}

// Carried actors follow the controlled motion of their carrier's body: its vessel's thrust and
// terrain gravity (not contacts or hinges), its rotation and the vessel's own carry, plus the
// gravity the carrier gives. See docs/simulation.md.
auto game_state::apply_carry(group_sim_physics& physics) -> void {
    auto& world = *physics.world;
    struct body_frame {
        physics_world::rigid_body_motion motion;
        carrier_acceleration             acceleration;
    };
    std::map<std::pair<vessel_id, uint32_t>, body_frame> frames;
    std::map<vessel_id, float>                           v_inverse_masses; // Of all a vessel's bodies; zero for a building, which does not move as a whole.
    for (const auto& [id, vessel] : physics.vessels) {
        double mass{};
        for (uint32_t index = 0; index < vessel.bodies.count; ++index) {
            const auto motion          = world.motion(vessel.body_handle(index));
            frames[{id, index}].motion = motion;
            if (motion.inverse_mass > 0)
                mass += 1.0 / motion.inverse_mass;
        }
        v_inverse_masses[id] = mass > 0 && !std::ranges::contains(vessel.bodies.v_fixed, true) ? static_cast<float>(1.0 / mass) : 0.f;
    }
    // What each carried actor rests on, from bodies within 5 cm of it or a walker's ground: a body of
    // its carrier's vessel or of one of that vessel's carriers, a free vessel, or an actor that rests
    // on something itself (a stack of crates). Touching only floating things is not rest.
    struct carried_body {
        handle_rigid_body              body;
        vessel_id                      carrier;
        float*                         p_debt;
        std::vector<handle_rigid_body> nearby{};
        handle_rigid_body              support{};
    };
    std::vector<carried_body> carried;
    for (auto& [id, vessel] : physics.vessels)
        if (vessel.carrier.vessel)
            carried.push_back({vessel.body, vessel.carrier.vessel, &vessel.support_debt, world.touching(vessel.body, k_support_margin)});
    for (auto& [id, walker] : physics.character_walkers)
        if (walker.carrier.vessel) {
            carried.push_back({walker.body, walker.carrier.vessel, &walker.support_debt, world.touching(walker.body, k_support_margin)});
            if (walker.ground && std::ranges::find(carried.back().nearby, walker.ground) == carried.back().nearby.end())
                carried.back().nearby.push_back(walker.ground);
        }
    for (bool wz_changed = true; wz_changed;) {
        wz_changed = false;
        for (auto& item : carried) {
            if (item.support)
                continue;
            const auto touches      = [&](handle_rigid_body other) { return std::ranges::find(item.nearby, other) != item.nearby.end(); };
            const auto touched_body = [&](const simulated_vessel& vessel) {
                for (uint32_t index = 0; index < vessel.bodies.count; ++index)
                    if (touches(vessel.body_handle(index)))
                        return vessel.body_handle(index);
                return handle_rigid_body{};
            };
            for (vessel_id link = item.carrier; link && !item.support; link = physics.vessels.at(link).carrier.vessel)
                item.support = touched_body(physics.vessels.at(link));
            for (const auto& [id, vessel] : physics.vessels)
                if (!item.support && !vessel.carrier.vessel)
                    item.support = touched_body(vessel);
            for (const auto& other : carried)
                if (!item.support && other.support && touches(other.body))
                    item.support = other.body;
            wz_changed = wz_changed || static_cast<bool>(item.support);
        }
    }

    // A vessel resting on something does not fall, so the gravity its carrier gives is left out of
    // the frame its actors share.
    const auto rests = [&](handle_rigid_body body) {
        const auto found = std::ranges::find(carried, body, &carried_body::body);
        return found != carried.end() && static_cast<bool>(found->support);
    };
    const auto accelerate = [&](this const auto& self, vessel_id carrier, uint32_t index, const glm::dvec3& point, const glm::dvec3& velocity, glm::vec3 gravity) -> std::pair<glm::vec3, glm::vec3> {
        auto& frame = frames.at({carrier, index});
        if (!frame.acceleration.done) {
            const auto& vessel         = physics.vessels.at(carrier);
            frame.acceleration.linear  = vessel.known_force * v_inverse_masses.at(carrier) + vessel.terrain_gravity;
            frame.acceleration.angular = frame.motion.inverse_inertia * vessel.v_known_torques.at(index);
            if (const auto reading = read_carrier(physics, vessel.carrier, frames.at({carrier, 0}).motion.center_of_mass)) {
                const auto& root              = frames.at({carrier, 0}).motion;
                const auto [linear, angular]  = self(vessel.carrier.vessel, reading->index, root.center_of_mass, root.linear_velocity, rests(vessel.body) ? glm::vec3{} : reading->gravity);
                frame.acceleration.linear    += linear;
                frame.acceleration.angular   += angular;
            }
            frame.acceleration.done = true;
        }
        const auto&     motion   = frame.motion;
        const glm::vec3 r        = point - motion.center_of_mass;
        const glm::vec3 w        = motion.angular_velocity;
        const glm::vec3 relative = glm::vec3{velocity - motion.linear_velocity} - glm::cross(w, r);
        const glm::vec3 linear   = frame.acceleration.linear + glm::cross(frame.acceleration.angular, r) + glm::cross(w, glm::cross(w, r)) + 2.0f * glm::cross(w, relative) + gravity;
        return {linear, frame.acceleration.angular};
    };
    // The carrier's gravity has a reaction, which goes to what the actor rests on, so its weight on
    // the floor is balanced there and an actor floating or jumping inside pushes on nothing until it
    // lands. What the gravity gives an actor in the air is owed and paid on landing, less any upward
    // thrust, so a jump nets nothing, an actor arriving from outside delivers only the momentum it
    // brought, and a vessel hovering on thrust owes nothing. Floating actors that touch pass the
    // debt along.
    const auto react = [&](glm::vec3 gravity, const physics_world::rigid_body_motion& actor, handle_rigid_body body, glm::vec3 thrust) {
        const float strength = glm::length(gravity);
        if (actor.inverse_mass <= 0 || strength <= 0)
            return;
        const auto& item = *std::ranges::find(carried, body, &carried_body::body);
        const auto  up   = -gravity / strength;
        if (carry == carry_model::resting_reaction) {
            if (item.support) {
                const auto force = up * (strength / actor.inverse_mass);
                world.add_force_and_torque(item.support, force, glm::cross(glm::vec3{actor.center_of_mass - world.motion(item.support).center_of_mass}, force));
            }
            return;
        }
        float& debt = *item.p_debt;
        debt        = std::max(0.0f, debt + (strength / actor.inverse_mass - glm::dot(thrust, up)) * engine.tick_seconds());
        if (item.support) {
            const auto force = up * (debt / engine.tick_seconds());
            debt             = 0;
            world.add_force_and_torque(item.support, force, glm::cross(glm::vec3{actor.center_of_mass - world.motion(item.support).center_of_mass}, force));
            return;
        }
        if (const auto other = std::ranges::find_if(carried, [&](const carried_body& o) { return o.body != body && std::ranges::find(item.nearby, o.body) != item.nearby.end(); }); other != carried.end()) {
            *other->p_debt += debt;
            debt            = 0;
        }
    };
    // A carried vessel's other bodies receive the same frame, but only body 0's weight is balanced.
    for (auto& [id, vessel] : physics.vessels) {
        const auto& root    = frames.at({id, 0}).motion;
        const auto  reading = read_carrier(physics, vessel.carrier, root.center_of_mass);
        if (!reading)
            continue;
        for (uint32_t index = 0; index < vessel.bodies.count; ++index) {
            const auto& motion           = frames.at({id, index}).motion;
            const auto [linear, angular] = accelerate(vessel.carrier.vessel, reading->index, motion.center_of_mass, motion.linear_velocity, reading->gravity);
            world.add_velocity(vessel.body_handle(index), linear * engine.tick_seconds(), angular * engine.tick_seconds());
        }
        react(reading->gravity, root, vessel.body, vessel.known_force);
    }
    for (auto& [id, walker] : physics.character_walkers) {
        const auto motion  = world.motion(walker.body);
        const auto reading = read_carrier(physics, walker.carrier, motion.center_of_mass);
        if (!reading)
            continue;
        world.add_velocity(walker.body, accelerate(walker.carrier.vessel, reading->index, motion.center_of_mass, motion.linear_velocity, reading->gravity).first * engine.tick_seconds(), {});
        react(reading->gravity, motion, walker.body, walker.thrust);
    }
}
