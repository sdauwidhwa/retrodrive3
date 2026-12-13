#include "gameplay/game_state.hpp"

auto cargo_crate_shape() -> const JPH::Shape* {
    static const JPH::RefConst<JPH::Shape> shape = [] {
        ensure_jolt_initialized();
        return JPH::RefConst<JPH::Shape>(new JPH::BoxShape(JPH::Vec3::sReplicate(k_cargo_crate_half_extent)));
    }();
    return shape.GetPtr();
}

auto game_state::apply_cargo_crate_command(const game_command& command, command_result& result) -> void {
    auto& physics = physics_group();
    if (!allowed_control_modes.spectator) {
        result.status = command_status::building_disabled;
        return;
    }
    if (const auto* remove = std::get_if<despawn_cargo_crate_command>(&command)) {
        result.crate     = remove->crate;
        const auto found = physics.cargo_crates.find(remove->crate);
        if (found == physics.cargo_crates.end()) {
            result.status = command_status::unknown_crate;
            return;
        }
        physics.world->destroy(found->second.body);
        physics.cargo_crates.erase(found);
        return;
    }
    const auto& create = std::get<spawn_cargo_crate_command>(command);
    if (physics.cargo_crates.size() >= k_max_cargo_crates) {
        result.status = command_status::crate_limit;
        return;
    }
    if (!m_next_cargo_crate)
        throw std::overflow_error("crate identities exhausted");
    auto& world = request_world(physics);
    if (physics.wz_empty())
        world.rebase_world_origin(create.position);
    if (glm::length(create.position - world.world_origin()) > 32768.0) {
        result.status = command_status::outside_physics_area;
        return;
    }
    glm::quat  rotation{1, 0, 0, 0};
    glm::dvec3 velocity = world.origin_velocity();
    vessel_id  carrier  = carrier_at(physics, create.position);
    if (carrier) {
        const auto body   = physics.vessels.at(carrier).body;
        const auto motion = world.motion(body);
        rotation          = world.get_world_transform(body).rotation;
        velocity          = motion.linear_velocity + glm::dvec3{glm::cross(motion.angular_velocity, glm::vec3{create.position - motion.center_of_mass})};
    }
    if (world.wz_overlaps(cargo_crate_shape(), create.position, rotation)) {
        result.status = command_status::occupied_space;
        return;
    }
    const auto body = world.create_rigid_body_world(cargo_crate_shape(), k_cargo_crate_mass, create.position, rotation, glm::vec3{velocity});
    if (!body)
        throw std::runtime_error("could not create crate body");
    result.crate = m_next_cargo_crate++;
    physics.cargo_crates.emplace(result.crate, simulated_cargo_crate{.body = body, .carrier = carrier, .inventories = empty_inventories(container_kind::cargo_crate)});
}

auto game_state::sample_cargo_crates(double server_time, std::span<const vessel_state> vessels) const -> std::vector<cargo_crate_state> {
    if (!std::isfinite(server_time))
        throw std::invalid_argument("invalid crate presentation time");
    std::scoped_lock lock(m_command_mutex);
    for (size_t i = 1; i < m_vessel_history.size(); ++i)
        if (server_time <= tick_game_to_seconds(m_vessel_history[i].tick))
            return interpolate_cargo_crates(m_vessel_history[i - 1], m_vessel_history[i], server_time, vessels);
    return interpolate_cargo_crates(m_vessel_snapshot, m_vessel_snapshot, server_time, vessels);
}
