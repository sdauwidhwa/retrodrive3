#include "gameplay/game_state.hpp"
#include "perf/zone_marker.hpp"

auto game_state::apply_ship_command(player_id player, const game_command& command, command_result& result) -> void {
    std::visit([&](const auto& value) {
        using T = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<T, spawn_ship_command>) {
            if (m_ships.size() >= k_max_ships || std::ranges::any_of(m_ships, [=](const auto& pair) { return pair.second.owner == player; })) {
                result.status = command_status::ship_limit;
                return;
            }
            if (!m_next_ship)
                throw std::overflow_error("server ship identities exhausted");
            auto& physics  = request_physics();
            // Identical initial client cameras must not create overlapping hulls. The server
            // chooses a nearby free slot and the clients render the returned position.
            auto  position = value.position;
            bool  free     = false;
            for (size_t attempt = 0; attempt < 2 * k_max_ships; ++attempt) {
                const double offset = attempt == 0 ? 0.0 : (attempt % 2 ? 1.0 : -1.0) * static_cast<double>((attempt + 1) / 2) * 6.0;
                position            = value.position + glm::dvec3{offset, 0, 0};
                if (std::abs(position.x) > 4096)
                    continue;
                free = std::ranges::none_of(m_ships, [&](const auto& pair) {
                    return glm::length(physics.get_world_transform(pair.second.body).position - position) < 5.0;
                });
                if (free)
                    break;
            }
            if (!free) {
                result.status = command_status::ship_limit;
                return;
            }
            JPH::RefConst<JPH::Shape> shape = new JPH::BoxShape(JPH::Vec3(k_ship_half_extent.x, k_ship_half_extent.y, k_ship_half_extent.z));
            const auto                body  = physics.create_rigid_body_world(shape, k_ship_mass, position, glm::quat{1, 0, 0, 0});
            if (!body)
                throw std::runtime_error("ship body creation failed");
            result.ship = m_next_ship++;
            m_ships.emplace(result.ship, simulated_ship{.owner = player, .body = body});
        } else if constexpr (std::is_same_v<T, despawn_ship_command> || std::is_same_v<T, control_ship_command>) {
            result.ship      = value.ship;
            const auto found = m_ships.find(value.ship);
            if (found == m_ships.end()) {
                result.status = command_status::unknown_ship;
                return;
            }
            auto& ship = found->second;
            if (ship.owner != player) {
                result.status = command_status::not_owner;
                return;
            }
            if constexpr (std::is_same_v<T, despawn_ship_command>) {
                m_physics->destroy(ship.body);
                m_ships.erase(found);
            } else {
                ship.thrust        = value.thrust;
                ship.torque        = value.torque;
                ship.control_until = m_simulation_time + 0.25;
            }
        }
    },
               command);
}

auto game_state::step_ships(float dt) -> void {
    perf_zone_cpu zone("ship:physics");
    m_simulation_time += dt;
    for (auto it = m_ships.begin(); it != m_ships.end();) {
        auto& ship = it->second;
        bool  connected;
        {
            std::scoped_lock lock(m_command_mutex);
            connected = m_players.contains(ship.owner);
        }
        if (!connected) {
            m_physics->destroy(ship.body);
            it = m_ships.erase(it);
            continue;
        }
        if (m_simulation_time <= ship.control_until && (glm::dot(ship.thrust, ship.thrust) > 0 || glm::dot(ship.torque, ship.torque) > 0)) {
            const auto rotation = m_physics->get_world_transform(ship.body).rotation;
            m_physics->apply_force_and_torque(ship.body, rotation * (ship.thrust * 10000.0f), rotation * (ship.torque * 5000.0f));
        }
        ++it;
    }
    if (m_physics)
        m_physics->step(dt);
    ship_snapshot snapshot{.tick = tick_number(), .time = m_simulation_time};
    for (const auto& [id, ship] : m_ships) {
        const auto pose              = m_physics->get_world_transform(ship.body);
        const auto [linear, angular] = m_physics->velocities(ship.body);
        snapshot.ships.push_back({id, ship.owner, pose.position, pose.rotation, linear, angular});
    }
    std::ranges::sort(snapshot.ships, {}, &ship_state::id);
    std::scoped_lock lock(m_command_mutex);
    m_ship_snapshot = std::move(snapshot);
}

auto game_state::ships() const -> ship_snapshot {
    std::scoped_lock lock(m_command_mutex);
    return m_ship_snapshot;
}

auto game_state::apply_server_ships(ship_snapshot value) -> bool {
    if (!m_replica)
        throw std::logic_error("authority cannot import client ship state");
    if (!valid_ship_snapshot(value))
        throw std::invalid_argument("invalid ship snapshot");
    std::scoped_lock lock(m_command_mutex);
    if (m_closed || (!m_ship_history.empty() && (value.tick <= m_ship_snapshot.tick || value.time <= m_ship_snapshot.time)))
        return false;
    m_tick          = value.tick;
    m_ship_snapshot = value;
    m_ship_history.push_back(std::move(value));
    while (m_ship_history.size() > 32)
        m_ship_history.pop_front();
    return true;
}

auto game_state::sample_ships(double server_time) const -> std::vector<ship_state> {
    if (!std::isfinite(server_time))
        throw std::invalid_argument("invalid ship presentation time");
    std::scoped_lock lock(m_command_mutex);
    if (m_ship_history.empty())
        return m_ship_snapshot.ships;
    for (size_t i = 1; i < m_ship_history.size(); ++i)
        if (server_time <= m_ship_history[i].time) {
            const auto poses  = interpolate_ships(m_ship_history[i - 1], m_ship_history[i], server_time);
            auto       result = m_ship_snapshot.ships;
            for (auto& ship : result) {
                const auto found = std::ranges::lower_bound(poses, ship.id, {}, &ship_state::id);
                if (found != poses.end() && found->id == ship.id)
                    ship = *found;
            }
            return result;
        }
    return m_ship_snapshot.ships;
}
