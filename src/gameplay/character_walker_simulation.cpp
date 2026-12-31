#include "gameplay/game_state.hpp"
#include "gameplay/orientation.hpp"
#include "perf/zone_marker.hpp"

auto character_walker_shape() -> const JPH::Shape* {
    static const JPH::RefConst<JPH::Shape> shape = [] {
        ensure_jolt_initialized();
        return JPH::RefConst<JPH::Shape>(new JPH::CapsuleShape(k_character_walker_cylinder_half, k_character_walker_radius));
    }();
    return shape.GetPtr();
}

auto game_state::character_walker_reference(const group_sim_physics& physics, const simulated_character_walker& walker) const -> glm::quat {
    if (const auto reading = read_carrier(physics, walker.carrier, physics.world->get_world_transform(walker.body).position))
        return physics.world->get_world_transform(reading->body).rotation;
    return {1, 0, 0, 0};
}

auto game_state::character_walker_gravity(const group_sim_physics& physics, const simulated_character_walker& walker) const -> glm::vec3 {
    if (const auto reading = read_carrier(physics, walker.carrier, physics.world->get_world_transform(walker.body).position))
        return reading->gravity;
    return glm::vec3{terrain_system::environment_at(m_terrain_world.seed(), physics.world->get_world_transform(walker.body).position).gravity};
}

auto game_state::seat_world_position(const group_sim_physics& physics, vessel_id vessel, structure_part_id part, uint16_t seat) const -> std::optional<glm::dvec3> {
    const auto found = physics.vessels.find(vessel);
    if (!vessel || found == physics.vessels.end())
        return std::nullopt;
    const auto& parts = found->second.posed->parts;
    const auto  owner = std::ranges::find(parts, part, &structure_part::id);
    if (owner == parts.end())
        return std::nullopt;
    const auto handle = seat_position(*owner, seat);
    if (!handle)
        return std::nullopt;
    const auto pose = physics.world->get_world_transform(found->second.body);
    return pose.position + glm::dvec3{pose.rotation * *handle};
}

auto game_state::turn_hinge(group_sim_physics& physics, vessel_id vessel_id, structure_part_id part, float degrees) -> void {
    const auto found = physics.vessels.find(vessel_id);
    if (degrees == 0 || found == physics.vessels.end())
        return;
    auto&      vessel = found->second;
    const auto hinges = turning_hinges(*vessel.layout, vessel.bodies);
    const auto index  = std::ranges::find(hinges, part) - hinges.begin();
    if (index == std::ssize(hinges))
        return;
    const auto& hinge  = *part_geometry_of(*std::ranges::lower_bound(vessel.layout->parts, part, {}, &structure_part::id))->hinge;
    auto&       target = vessel.hinge_targets[part];
    target             = std::clamp(target + degrees, hinge.minimum, hinge.maximum);
    physics.world->set_hinge_target(vessel.v_hinges[index], glm::radians(target - hinge.angle));
}

auto game_state::operate_seat(group_sim_physics& physics, const simulated_character_walker& walker) -> void {
    const auto vessel = physics.vessels.find(walker.seat_vessel);
    if (vessel == physics.vessels.end())
        return;
    const auto& parts = vessel->second.layout->parts;
    const auto  part  = std::ranges::lower_bound(parts, walker.seat_part, {}, &structure_part::id);
    if (part == parts.end() || part->id != walker.seat_part)
        return;
    const auto* p_kind = seat_kind_of(*part, walker.seat_index);
    if (!p_kind)
        return;
    auto& commands = vessel->second.commands;
    for (const auto& behaviour : p_kind->behaviours)
        std::visit(
            [&]<class B>(const B& value) {
                if constexpr (std::is_same_v<B, seat_behaviour_turn_hinge>)
                    turn_hinge(physics, walker.seat_vessel, walker.seat_part, -walker.seat_inputs.axes[value.axis] * value.degrees_per_second * engine.tick_seconds());
                else if constexpr (std::is_same_v<B, seat_behaviour_turn_crank>)
                    vessel->second.crank_efforts[walker.seat_part] = std::clamp(walker.seat_inputs.axes[value.axis], -1.0f, 1.0f);
                else
                    for (const auto& [command, axis] : value.commands) {
                        const auto input      = walker.seat_inputs.axes[axis];
                        const auto momentary  = [&](float& target) { target = std::clamp(target + input, -1.0f, 1.0f); };
                        const auto maintained = [&](float& target) { target = std::clamp(target + input * value.maintained_per_second * static_cast<float>(engine.tick_seconds()), 0.0f, 1.0f); };
                        switch (command) {
                        case vessel_command_axis::pitch:
                            momentary(commands.pitch);
                            break;
                        case vessel_command_axis::yaw:
                            momentary(commands.yaw);
                            break;
                        case vessel_command_axis::roll:
                            momentary(commands.roll);
                            break;
                        case vessel_command_axis::throttle:
                            maintained(commands.throttle);
                            break;
                        case vessel_command_axis::buoyancy:
                            maintained(commands.buoyancy);
                            break;
                        }
                    }
            },
            behaviour);
}

auto game_state::apply_character_walker_command(player_id player, const game_command& command, command_result& result) -> void {
    if (const auto* create = std::get_if<spawn_character_walker_command>(&command)) {
        if (!allowed_control_modes.wz_debug_free_camera && !allowed_control_modes.piloting) {
            result.status = command_status::piloting_disabled;
            return;
        }
        if (character_walker_count() >= engine.character_walkers) {
            result.status = command_status::character_limit;
            return;
        }
        size_t owned{};
        for (const auto& tick_group : m_v_group_sim_tick)
            for (const auto& physics : tick_group.v_group_sim_physics)
                owned += std::ranges::count(physics.character_walkers, player, [](const auto& item) { return item.second.player; });
        if (owned >= rules.limit_count_player_character_base) {
            result.status = command_status::player_character_limit;
            return;
        }
        if (!m_next_character_walker)
            throw std::overflow_error("character identities exhausted");
        const auto position = allowed_control_modes.wz_debug_free_camera ? create->position : world_spawn();
        auto&      physics  = group_sim_for(position, k_character_walker_bounding_radius, {});
        auto&      world    = *physics.world;
        const auto body     = world.create_rigid_body_world(character_walker_shape(), actor_definition_of(container_kind::character_walker).mass, position, {1, 0, 0, 0}, world.origin_velocity(), true, 0.0f);
        if (!body)
            throw std::runtime_error("could not create character body");
        result.character = m_next_character_walker++;
        physics.character_walkers.emplace(result.character, simulated_character_walker{.faction = faction_of_player(player), .player = player, .body = body, .inventories = empty_inventories(container_kind::character_walker)});
        return;
    }
    const auto id      = std::visit([](const auto& value) -> character_walker_id {
        if constexpr (requires { value.character; })
            return value.character;
        else
            return 0;
    },
                                    command);
    result.character   = id;
    const auto located = find_character_walker(id);
    if (!located.p_walker) {
        result.status = command_status::unknown_character;
        return;
    }
    auto& physics = *located.p_physics;
    auto& walker  = *located.p_walker;
    if (walker.player != player) {
        result.status = command_status::not_owner;
        return;
    }
    if (const auto* hold = std::get_if<hold_item_command>(&command)) {
        auto& target = hold->hand == hand_side::main ? walker.held_main_hand : walker.held_off_hand;
        if (!hold->item) {
            target.reset();
            return;
        }
        const auto& inventories = *walker.inventories;
        if (wz_hands_busy(inventories)) {
            result.status = command_status::hands_busy;
            return;
        }
        const auto* p_stack = held_stack(inventories, id, hold->item);
        if (!p_stack) {
            result.status = command_status::not_holdable;
            return;
        }
        const auto grip = find_module<holdable_module>(item_definition_of(p_stack->kind))->grip;
        if (!wz_grip_allows(grip, hold->hand)) {
            result.status = command_status::wrong_hand;
            return;
        }
        if (grip == item_grip::two_hands) {
            walker.held_main_hand = hold->item;
            walker.held_off_hand.reset();
            return;
        }
        auto& other = hold->hand == hand_side::main ? walker.held_off_hand : walker.held_main_hand;
        if (other == hold->item && p_stack->count < 2)
            other.reset();
        if (hold->hand == hand_side::off && walker.held_main_hand)
            if (const auto* p_main = held_stack(inventories, id, walker.held_main_hand); p_main && find_module<holdable_module>(item_definition_of(p_main->kind))->grip == item_grip::two_hands)
                walker.held_main_hand.reset();
        target = hold->item;
        return;
    }
    if (const auto* gather = std::get_if<gather_command>(&command)) {
        walker.extract          = gather->target;
        walker.extract_progress = 0;
        walker.extract_fraction = 0;
        return;
    }
    if (const auto* take = std::get_if<take_seat_command>(&command)) {
        result.vessel = take->vessel;
        if (!take->vessel) {
            walker.seat_vessel = 0;
            walker.seat_part   = 0;
            walker.seat_index  = 0;
            return;
        }
        if (!physics.vessels.contains(take->vessel)) {
            result.status = find_vessel(take->vessel).p_vessel ? command_status::out_of_reach : command_status::unknown_vessel;
            return;
        }
        // Seats of other factions' vessels are for factions those consider allied.
        if (const auto owner = physics.vessels.at(take->vessel).faction; owner != walker.faction) {
            std::scoped_lock lock(m_command_mutex);
            const auto*      p_owner = find_faction(m_faction_roster, owner);
            if (!p_owner || stance_toward(*p_owner, walker.faction) != faction_stance::allied) {
                result.status = command_status::not_owner;
                return;
            }
        }
        const auto handle = seat_world_position(physics, take->vessel, take->part, take->seat_index);
        if (!handle) {
            result.status = command_status::no_seat;
            return;
        }
        for (const auto& [other_id, other] : physics.character_walkers)
            if (other_id != id && other.seat_vessel == take->vessel && other.seat_part == take->part && other.seat_index == take->seat_index) {
                result.status = command_status::seat_taken;
                return;
            }
        if (glm::distance(physics.world->motion(walker.body).center_of_mass, *handle) > character_walker_capabilities_of().seat_reach) {
            result.status = command_status::out_of_reach;
            return;
        }
        walker.seat_vessel = take->vessel;
        walker.seat_part   = take->part;
        walker.seat_index  = take->seat_index;
        walker.extract.reset();
    } else if (const auto* control = std::get_if<control_character_walker_command>(&command)) {
        if (!allowed_control_modes.piloting) {
            result.status = command_status::piloting_disabled;
            return;
        }
        walker.move        = glm::clamp(control->move, -1.0f, 1.0f);
        walker.seat_inputs = control->seat_inputs;
        for (auto& axis : walker.seat_inputs.axes)
            axis = std::clamp(axis, -1.0f, 1.0f);
        walker.control_until = m_tick_game_head + engine.tick_game_per_second / 4;
        if (glm::length(walker.move) > 0.1f)
            walker.extract.reset();
        if (control->reference_epoch == walker.reference_epoch)
            walker.look = glm::normalize(control->look);
    } else {
        physics.world->destroy(walker.body);
        physics.character_walkers.erase(id);
    }
}

// Hands let go of what is no longer a quick item, or no longer fits the grip rules, and of everything
// while something bulky is carried.
auto game_state::settle_held_items(character_walker_id id, simulated_character_walker& walker) -> void {
    const auto& inventories = *walker.inventories;
    if (wz_hands_busy(inventories)) {
        walker.held_main_hand.reset();
        walker.held_off_hand.reset();
        return;
    }
    const auto grip_of = [&](std::optional<held_item>& held, hand_side hand) -> std::optional<item_grip> {
        const auto* p_stack = held_stack(inventories, id, held);
        if (p_stack)
            if (const auto grip = find_module<holdable_module>(item_definition_of(p_stack->kind))->grip; wz_grip_allows(grip, hand))
                return grip;
        held.reset();
        return std::nullopt;
    };
    const auto main = grip_of(walker.held_main_hand, hand_side::main);
    const auto off  = grip_of(walker.held_off_hand, hand_side::off);
    if (main && off && (*main == item_grip::two_hands || (walker.held_main_hand == walker.held_off_hand && held_stack(inventories, id, walker.held_main_hand)->count < 2)))
        walker.held_off_hand.reset();
}

// Walkers stand only where gravity holds them. Grounded walkers steer their velocity relative to
// whatever they stand on; others use the EVA backpack along their look. Runs before carry, so both sides of a contact share the carrier's acceleration.
auto game_state::control_character_walkers(group_sim_physics& physics, uint64_t tick) -> void {
    auto& world = *physics.world;
    // Helms set the momentary commands afresh each tick; the next tick's forces read them.
    for (auto& [id, vessel] : physics.vessels)
        vessel.commands.pitch = vessel.commands.yaw = vessel.commands.roll = 0;
    for (auto& [id, walker] : physics.character_walkers) {
        {
            std::scoped_lock lock(m_command_mutex);
            if (!m_players.contains(walker.player))
                walker.control_until = 0;
        }
        // A seated character stays there; leaving its reach or losing the part gets it off.
        if (walker.seat_vessel) {
            const auto handle = seat_world_position(physics, walker.seat_vessel, walker.seat_part, walker.seat_index);
            if (!handle || glm::distance(world.motion(walker.body).center_of_mass, *handle) > character_walker_capabilities_of().seat_reach + 0.5) {
                walker.seat_vessel = 0;
                walker.seat_part   = 0;
                walker.seat_index  = 0;
            }
        }
        settle_held_items(id, walker);
        const auto gravity = character_walker_gravity(physics, walker);
        const auto look    = character_walker_reference(physics, walker) * walker.look;
        walker.stance      = stance_from_look(look, gravity);
        world.set_rotation(walker.body, walker.stance);
        walker.grounded                              = false;
        walker.ground                                = {};
        walker.thrust                                = {};
        const auto                            motion = world.motion(walker.body);
        glm::vec3                             up{};
        std::optional<physics_world::ray_hit> hit;
        if (gravity_alignment(gravity) > 0) {
            up  = -glm::normalize(gravity);
            hit = world.cast_ray(motion.center_of_mass, -up * (k_character_walker_cylinder_half + k_character_walker_radius + 0.15f), walker.body);
            if (hit && glm::dot(hit->normal, up) > 0.6f) {
                walker.grounded = true;
                walker.ground   = hit->body;
            }
        }
        step_character_action_states(walker.action_states, character_walker_capabilities_of().action_state_root.index, {.wz_grounded = walker.grounded, .wz_seated = walker.seat_vessel != 0, .wz_extraction_requested = walker.extract.has_value()}, tick);
        walker.action_behaviours     = character_action_behaviours(walker.action_states);
        const auto wz_active         = [&](character_action_behaviour_set bit) { return (walker.action_behaviours & bit) != 0; };
        const auto wz_operating_seat = wz_active(character_action_behaviour_bit<action_behaviour_operate_seat>());
        if (wz_operating_seat && tick < walker.control_until)
            operate_seat(physics, walker);
        const auto move = tick < walker.control_until && !wz_operating_seat ? walker.move : glm::vec3{};
        if (walker.grounded && wz_active(character_action_behaviour_bit<action_behaviour_walk>())) {
            const auto                                      right = walker.stance * glm::vec3{-1, 0, 0};
            glm::dvec3                                      ground{};
            std::optional<physics_world::rigid_body_motion> support;
            if (hit->body) {
                support = world.motion(hit->body);
                ground  = support->linear_velocity + glm::dvec3{glm::cross(support->angular_velocity, glm::vec3{motion.center_of_mass - support->center_of_mass})};
            }
            const glm::vec3 relative  = motion.linear_velocity - ground;
            auto            desired   = walker.stance * glm::vec3{0, 0, move.z} + right * move.x;
            desired                  -= up * glm::dot(desired, up);
            if (glm::length(desired) > 1)
                desired = glm::normalize(desired);
            auto       change = desired * character_walker_capabilities_of().walk_speed - (relative - up * glm::dot(relative, up));
            const auto limit  = character_walker_capabilities_of().walk_acceleration * engine.tick_seconds();
            if (glm::length(change) > limit)
                change *= limit / glm::length(change);
            if (move.y > 0.5f && glm::dot(relative, up) < 0.5f)
                change += up * character_walker_capabilities_of().jump_speed;
            world.add_velocity(walker.body, change, {});
            // Walking and jumping push the ground back.
            if (support && support->inverse_mass > 0) {
                const auto push = -change / (motion.inverse_mass * engine.tick_seconds());
                world.add_force_and_torque(hit->body, push, glm::cross(glm::vec3{motion.center_of_mass - support->center_of_mass}, push));
            }
        }
        if (!walker.grounded && move != glm::vec3{} && wz_active(character_action_behaviour_bit<action_behaviour_backpack>())) {
            auto thrust = look * glm::vec3{-move.x, move.y, move.z};
            if (glm::length(thrust) > 1)
                thrust = glm::normalize(thrust);
            walker.thrust = thrust * character_walker_capabilities_of().thrust_force;
            world.add_velocity(walker.body, walker.thrust * (motion.inverse_mass * engine.tick_seconds()), {});
        }
    }
}

auto game_state::sample_character_walkers(double server_time, std::span<const vessel_state> vessels) const -> std::vector<character_walker_state> {
    if (!std::isfinite(server_time))
        throw std::invalid_argument("invalid character presentation time");
    std::scoped_lock lock(m_command_mutex);
    for (size_t i = 1; i < m_vessel_history.size(); ++i)
        if (server_time <= engine.ticks_to_seconds(m_vessel_history[i].tick))
            return interpolate_character_walkers(m_vessel_history[i - 1], m_vessel_history[i], server_time, vessels, engine);
    return interpolate_character_walkers(m_vessel_snapshot, m_vessel_snapshot, server_time, vessels, engine);
}
