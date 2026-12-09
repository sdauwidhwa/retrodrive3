#include "gameplay/game_state.hpp"
#include "perf/zone_marker.hpp"

auto character_walker_shape() -> const JPH::Shape* {
    static const JPH::RefConst<JPH::Shape> shape = [] {
        ensure_jolt_initialized();
        return JPH::RefConst<JPH::Shape>(new JPH::CapsuleShape(k_character_walker_cylinder_half, k_character_walker_radius));
    }();
    return shape.GetPtr();
}

namespace {
auto look_direction(float yaw, float pitch) -> glm::vec3 {
    return {std::sin(yaw) * std::cos(pitch), std::sin(pitch), std::cos(yaw) * std::cos(pitch)};
}
}

auto game_state::character_walker_reference(const group_sim_physics& physics, const simulated_character_walker& walker) const -> glm::quat {
    if (const auto carrier = physics.vessels.find(walker.carrier); walker.carrier && carrier != physics.vessels.end())
        return physics.world->get_world_transform(carrier->second.body).rotation;
    return walker.reference;
}

auto game_state::apply_character_walker_command(player_id player, const game_command& command, command_result& result) -> void {
    auto& physics = physics_group();
    if (const auto* create = std::get_if<spawn_character_walker_command>(&command)) {
        if (!allowed_control_modes.spectator) {
            result.status = command_status::building_disabled;
            return;
        }
        if (physics.character_walkers.size() >= k_max_character_walkers ||
            std::ranges::any_of(physics.character_walkers, [=](const auto& pair) { return pair.second.owner == player; })) {
            result.status = command_status::character_limit;
            return;
        }
        if (!m_next_character_walker)
            throw std::overflow_error("character identities exhausted");
        auto& world = request_world(physics);
        if (physics.vessels.empty() && physics.character_walkers.empty())
            world.rebase_world_origin(create->position);
        if (glm::length(create->position - world.world_origin()) > 32768.0) {
            result.status = command_status::outside_physics_area;
            return;
        }
        const auto body = world.create_rigid_body_world(character_walker_shape(), k_character_walker_mass, create->position, {1, 0, 0, 0}, world.origin_velocity(), true, 0.0f);
        if (!body)
            throw std::runtime_error("could not create character body");
        result.character = m_next_character_walker++;
        physics.character_walkers.emplace(result.character, simulated_character_walker{.owner = player, .body = body});
        return;
    }
    const auto id    = std::visit([](const auto& value) -> character_walker_id {
        if constexpr (requires { value.character; })
            return value.character;
        else
            return 0;
    },
                                  command);
    result.character = id;
    const auto found = physics.character_walkers.find(id);
    if (found == physics.character_walkers.end()) {
        result.status = command_status::unknown_character;
        return;
    }
    auto& walker = found->second;
    if (walker.owner != player) {
        result.status = command_status::not_owner;
        return;
    }
    if (const auto* control = std::get_if<control_character_walker_command>(&command)) {
        if (!allowed_control_modes.may_pilot(player, walker.owner)) {
            result.status = command_status::piloting_disabled;
            return;
        }
        walker.move          = glm::clamp(control->move, -1.0f, 1.0f);
        walker.control_until = m_tick_game_head + k_tick_game_per_second / 4;
        if (control->reference_epoch == walker.reference_epoch) {
            walker.yaw   = std::remainder(control->yaw, 2 * std::numbers::pi_v<float>);
            walker.pitch = std::clamp(control->pitch, -1.5f, 1.5f);
        }
    } else {
        physics.world->destroy(walker.body);
        physics.character_walkers.erase(found);
    }
}

// Grounded walkers steer their velocity relative to whatever they stand on; others use the EVA
// backpack. Runs before carry, so both sides of a contact share the carrier's acceleration.
auto game_state::control_character_walkers(group_sim_physics& physics, uint64_t tick) -> void {
    auto& world = *physics.world;
    for (auto& [id, walker] : physics.character_walkers) {
        {
            std::scoped_lock lock(m_command_mutex);
            if (!m_players.contains(walker.owner))
                walker.control_until = 0;
        }
        const auto move      = tick < walker.control_until ? walker.move : glm::vec3{};
        const auto reference = character_walker_reference(physics, walker);
        const auto up        = reference * glm::vec3{0, 1, 0};
        const auto heading   = reference * glm::angleAxis(walker.yaw, glm::vec3{0, 1, 0});
        world.set_rotation(walker.body, heading);
        const auto motion = world.motion(walker.body);
        const auto hit    = world.cast_ray(motion.center_of_mass, -up * (k_character_walker_cylinder_half + k_character_walker_radius + 0.15f), walker.body);
        walker.grounded   = hit && glm::dot(hit->normal, up) > 0.6f;
        const auto right  = heading * glm::vec3{-1, 0, 0};
        if (walker.grounded) {
            glm::dvec3 ground{};
            if (hit->body) {
                const auto support = world.motion(hit->body);
                ground             = support.linear_velocity + glm::dvec3{glm::cross(support.angular_velocity, glm::vec3{motion.center_of_mass - support.center_of_mass})};
            }
            const glm::vec3 relative = motion.linear_velocity - ground;
            auto            desired  = heading * glm::vec3{0, 0, move.z} + right * move.x;
            if (glm::length(desired) > 1)
                desired = glm::normalize(desired);
            auto       change = desired * k_character_walker_walk_speed - (relative - up * glm::dot(relative, up));
            const auto limit  = k_character_walker_walk_acceleration * k_tick_game_seconds;
            if (glm::length(change) > limit)
                change *= limit / glm::length(change);
            if (move.y > 0.5f && glm::dot(relative, up) < 0.5f)
                change += up * k_character_walker_jump_speed;
            world.add_velocity(walker.body, change, {});
        } else if (move != glm::vec3{}) {
            auto thrust = reference * look_direction(walker.yaw, walker.pitch) * move.z + right * move.x + up * move.y;
            if (glm::length(thrust) > 1)
                thrust = glm::normalize(thrust);
            world.add_velocity(walker.body, thrust * (k_character_walker_thrust_acceleration * k_tick_game_seconds), {});
        }
    }
}

auto game_state::sample_character_walkers(double server_time, std::span<const vessel_state> vessels) const -> std::vector<character_walker_state> {
    if (!std::isfinite(server_time))
        throw std::invalid_argument("invalid character presentation time");
    std::scoped_lock lock(m_command_mutex);
    for (size_t i = 1; i < m_vessel_history.size(); ++i)
        if (server_time <= tick_game_to_seconds(m_vessel_history[i].tick))
            return interpolate_character_walkers(m_vessel_history[i - 1], m_vessel_history[i], server_time, vessels);
    return interpolate_character_walkers(m_vessel_snapshot, m_vessel_snapshot, server_time, vessels);
}
