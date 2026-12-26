#include "gameplay/game_state.hpp"

auto cargo_crate_shape() -> const JPH::Shape* {
    static const JPH::RefConst<JPH::Shape> shape = [] {
        ensure_jolt_initialized();
        return JPH::RefConst<JPH::Shape>(new JPH::BoxShape(JPH::Vec3::sReplicate(k_cargo_crate_half_extent)));
    }();
    return shape.GetPtr();
}

auto game_state::apply_cargo_crate_command(const game_command& command, command_result& result) -> void {
    if (!allowed_control_modes.spectator) {
        result.status = command_status::building_disabled;
        return;
    }
    if (const auto* remove = std::get_if<despawn_cargo_crate_command>(&command)) {
        result.crate       = remove->crate;
        const auto located = find_cargo_crate(remove->crate);
        if (!located.p_crate) {
            result.status = command_status::unknown_crate;
            return;
        }
        located.p_physics->world->destroy(located.p_crate->body);
        located.p_physics->cargo_crates.erase(remove->crate);
        return;
    }
    const auto& create = std::get<spawn_cargo_crate_command>(command);
    if (cargo_crate_count() >= engine.cargo_crates) {
        result.status = command_status::crate_limit;
        return;
    }
    if (!m_next_cargo_crate)
        throw std::overflow_error("crate identities exhausted");
    auto&      physics = group_sim_for(create.position, k_cargo_crate_bounding_radius, {});
    auto&      world   = *physics.world;
    glm::quat  rotation{1, 0, 0, 0};
    glm::dvec3 velocity = world.origin_velocity();
    const auto carrier  = carrier_at(physics, create.position);
    if (const auto reading = read_carrier(physics, carrier, create.position)) {
        const auto body   = reading->body;
        const auto motion = world.motion(body);
        rotation          = world.get_world_transform(body).rotation;
        velocity          = motion.linear_velocity + glm::dvec3{glm::cross(motion.angular_velocity, glm::vec3{create.position - motion.center_of_mass})};
    }
    if (world.wz_overlaps(cargo_crate_shape(), create.position, rotation)) {
        result.status = command_status::occupied_space;
        erase_empty_groups_sim();
        return;
    }
    const auto body = world.create_rigid_body_world(cargo_crate_shape(), actor_definition_of(container_kind::cargo_crate).mass, create.position, rotation, glm::vec3{velocity});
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
        if (server_time <= engine.ticks_to_seconds(m_vessel_history[i].tick))
            return interpolate_cargo_crates(m_vessel_history[i - 1], m_vessel_history[i], server_time, vessels, engine);
    return interpolate_cargo_crates(m_vessel_snapshot, m_vessel_snapshot, server_time, vessels, engine);
}
