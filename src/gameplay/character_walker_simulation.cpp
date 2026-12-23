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
    if (const auto carrier = physics.vessels.find(walker.carrier); walker.carrier && carrier != physics.vessels.end())
        return physics.world->get_world_transform(carrier->second.body).rotation;
    return {1, 0, 0, 0};
}

auto game_state::character_walker_gravity(const group_sim_physics& physics, const simulated_character_walker& walker) const -> glm::vec3 {
    if (physics.vessels.contains(walker.carrier))
        return character_walker_reference(physics, walker) * glm::vec3{0, -k_local_gravity, 0};
    return glm::vec3{terrain_system::environment_at(m_terrain_world.seed(), physics.world->get_world_transform(walker.body).position).gravity};
}

auto game_state::station_world_position(const group_sim_physics& physics, vessel_id vessel, structure_part_id part) const -> std::optional<glm::dvec3> {
    const auto found = physics.vessels.find(vessel);
    if (!vessel || found == physics.vessels.end())
        return std::nullopt;
    const auto& parts = found->second.group->parts;
    const auto  owner = std::ranges::find(parts, part, &structure_part::id);
    if (owner == parts.end())
        return std::nullopt;
    const auto handle = station_position(*owner);
    if (!handle)
        return std::nullopt;
    const auto pose = physics.world->get_world_transform(found->second.body);
    return pose.position + glm::dvec3{pose.rotation * *handle};
}

auto game_state::apply_character_walker_command(player_id player, const game_command& command, command_result& result) -> void {
    if (const auto* create = std::get_if<spawn_character_walker_command>(&command)) {
        if (!allowed_control_modes.spectator) {
            result.status = command_status::building_disabled;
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
        auto&      physics = group_sim_for(create->position, k_character_walker_bounding_radius, {});
        auto&      world   = *physics.world;
        const auto body    = world.create_rigid_body_world(character_walker_shape(), actor_definition_of(container_kind::character_walker).mass, create->position, {1, 0, 0, 0}, world.origin_velocity(), true, 0.0f);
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
    if (const auto* operate = std::get_if<operate_station_command>(&command)) {
        result.vessel = operate->vessel;
        if (!operate->vessel) {
            walker.station_vessel = 0;
            walker.station_part   = 0;
            return;
        }
        if (!physics.vessels.contains(operate->vessel)) {
            result.status = find_vessel(operate->vessel).p_vessel ? command_status::out_of_reach : command_status::unknown_vessel;
            return;
        }
        // Stations of other factions' vessels are for factions those consider allied.
        if (const auto owner = physics.vessels.at(operate->vessel).faction; owner != walker.faction) {
            std::scoped_lock lock(m_command_mutex);
            const auto*      p_owner = find_faction(m_faction_roster, owner);
            if (!p_owner || stance_toward(*p_owner, walker.faction) != faction_stance::allied) {
                result.status = command_status::not_owner;
                return;
            }
        }
        const auto handle = station_world_position(physics, operate->vessel, operate->part);
        if (!handle) {
            result.status = command_status::no_station;
            return;
        }
        for (const auto& [other_id, other] : physics.character_walkers)
            if (other_id != id && other.station_vessel == operate->vessel && other.station_part == operate->part) {
                result.status = command_status::station_taken;
                return;
            }
        if (glm::distance(physics.world->motion(walker.body).center_of_mass, *handle) > character_walker_capabilities_of().station_reach) {
            result.status = command_status::out_of_reach;
            return;
        }
        walker.station_vessel = operate->vessel;
        walker.station_part   = operate->part;
    } else if (const auto* control = std::get_if<control_character_walker_command>(&command)) {
        if (!allowed_control_modes.piloting) {
            result.status = command_status::piloting_disabled;
            return;
        }
        walker.move          = glm::clamp(control->move, -1.0f, 1.0f);
        walker.control_until = m_tick_game_head + engine.tick_game_per_second / 4;
        if (walker.extract != control->extract)
            walker.extract_progress = 0;
        walker.extract = control->extract;
        if (control->reference_epoch == walker.reference_epoch)
            walker.look = glm::normalize(control->look);
    } else {
        physics.world->destroy(walker.body);
        physics.character_walkers.erase(id);
    }
}

// Walkers stand only where gravity holds them. Grounded walkers steer their velocity relative to
// whatever they stand on; others use the EVA backpack along their look. Runs before carry, so both sides of a contact share the carrier's acceleration. With
// interior copies the walker is steered in both of its bodies, grounded by its interior first.
auto game_state::control_character_walkers(group_sim_physics& physics, uint64_t tick) -> void {
    auto& world = *physics.world;
    for (auto& [id, walker] : physics.character_walkers) {
        {
            std::scoped_lock lock(m_command_mutex);
            if (!m_players.contains(walker.player))
                walker.control_until = 0;
        }
        // A character on a station stays there; leaving its reach or losing the part gets it off.
        if (walker.station_vessel) {
            const auto handle = station_world_position(physics, walker.station_vessel, walker.station_part);
            if (!handle || glm::distance(world.motion(walker.body).center_of_mass, *handle) > character_walker_capabilities_of().station_reach + 0.5) {
                walker.station_vessel = 0;
                walker.station_part   = 0;
            }
        }
        const auto move    = tick < walker.control_until && !walker.station_vessel ? walker.move : glm::vec3{};
        const auto gravity = character_walker_gravity(physics, walker);
        const auto look    = character_walker_reference(physics, walker) * walker.look;
        walker.stance      = stance_from_look(look, gravity);
        const auto bodies  = actor_bodies(physics, k_walker_key + id, walker.body);
        for (const auto& item : bodies)
            item.p_world->set_rotation(item.body, glm::conjugate(item.rotation) * walker.stance);
        walker.grounded = false;
        walker.ground   = {};
        walker.thrust   = {};
        for (const auto& item : bodies) {
            if (gravity_alignment(gravity) <= 0)
                break;
            auto&      at     = *item.p_world;
            const auto into   = glm::conjugate(item.rotation);
            const auto up     = into * -glm::normalize(gravity);
            const auto motion = at.motion(item.body);
            const auto hit    = at.cast_ray(motion.center_of_mass, -up * (k_character_walker_cylinder_half + k_character_walker_radius + 0.15f), item.body);
            if (!hit || glm::dot(hit->normal, up) <= 0.6f)
                continue;
            walker.grounded = true;
            if (item.p_world == &world)
                walker.ground = hit->body;
            const auto                                      right = into * (walker.stance * glm::vec3{-1, 0, 0});
            glm::dvec3                                      ground{};
            std::optional<physics_world::rigid_body_motion> support;
            if (hit->body) {
                support = at.motion(hit->body);
                ground  = support->linear_velocity + glm::dvec3{glm::cross(support->angular_velocity, glm::vec3{motion.center_of_mass - support->center_of_mass})};
            }
            const glm::vec3 relative  = motion.linear_velocity - ground;
            auto            desired   = into * (walker.stance * glm::vec3{0, 0, move.z}) + right * move.x;
            desired                  -= up * glm::dot(desired, up);
            if (glm::length(desired) > 1)
                desired = glm::normalize(desired);
            auto       change = desired * character_walker_capabilities_of().walk_speed - (relative - up * glm::dot(relative, up));
            const auto limit  = character_walker_capabilities_of().walk_acceleration * engine.tick_seconds();
            if (glm::length(change) > limit)
                change *= limit / glm::length(change);
            if (move.y > 0.5f && glm::dot(relative, up) < 0.5f)
                change += up * character_walker_capabilities_of().jump_speed;
            for (const auto& other : bodies)
                other.p_world->add_velocity(other.body, glm::conjugate(other.rotation) * (item.rotation * change), {});
            // Walking and jumping push the ground back.
            if (support && support->inverse_mass > 0) {
                const auto push = -change / (motion.inverse_mass * engine.tick_seconds());
                at.add_force_and_torque(hit->body, push, glm::cross(glm::vec3{motion.center_of_mass - support->center_of_mass}, push));
            }
            break;
        }
        if (!walker.grounded && move != glm::vec3{}) {
            auto thrust = look * glm::vec3{-move.x, move.y, move.z};
            if (glm::length(thrust) > 1)
                thrust = glm::normalize(thrust);
            walker.thrust = thrust * character_walker_capabilities_of().thrust_force;
            for (const auto& item : bodies)
                item.p_world->add_velocity(item.body, glm::conjugate(item.rotation) * walker.thrust * (world.motion(walker.body).inverse_mass * engine.tick_seconds()), {});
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
