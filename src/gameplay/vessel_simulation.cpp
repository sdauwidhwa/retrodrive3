#include "gameplay/game_state.hpp"
#include "perf/zone_marker.hpp"

#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/StaticCompoundShape.h>
#include <set>

namespace {
auto part_shapes(part_kind kind) -> const std::vector<JPH::RefConst<JPH::Shape>>& {
    static const auto shapes = [] {
        std::array<std::vector<JPH::RefConst<JPH::Shape>>, static_cast<size_t>(part_kind::count)> result;
        for (size_t i = 0; i < result.size(); ++i) {
            const auto& def = part_definition(static_cast<part_kind>(i));
            for (const auto& piece : def.pieces) {
                JPH::Array<JPH::Vec3> points;
                for (auto p : piece.vertices)
                    points.emplace_back(p.x, p.y, p.z);
                JPH::ConvexHullShapeSettings hull(points, 0.01f);
                hull.mDensity    = def.density;
                const auto child = hull.Create();
                if (child.HasError())
                    throw std::logic_error(child.GetError().c_str());
                result[i].push_back(child.Get());
            }
        }
        return result;
    }();
    return shapes.at(static_cast<size_t>(kind));
}
auto group_shape(const structure_rigid_group& group) -> JPH::RefConst<JPH::Shape> {
    JPH::StaticCompoundShapeSettings compound;
    for (const auto& part : group.parts) {
        for (const auto& child : part_shapes(part.kind)) {
            const auto p = part.position;
            const auto q = part.rotation;
            compound.AddShape({p.x, p.y, p.z}, {q.x, q.y, q.z, q.w}, child.GetPtr(), part.id);
        }
    }
    auto shape = compound.Create();
    if (shape.HasError())
        throw std::logic_error(shape.GetError().c_str());
    return shape.Get();
}
}

auto game_state::placement_blocked(vessel_id ignore, const structure_part& part, glm::dvec3 origin, glm::quat rotation) const -> bool {
    for (const auto& [id, other] : m_vessels) {
        if (id == ignore)
            continue;
        const auto pose = m_physics->get_world_transform(other.body);
        if (overlaps_structure(part, origin, rotation, *other.group, pose.position, pose.rotation))
            return true;
    }
    return false;
}

auto game_state::apply_vessel_command(player_id player, const game_command& command, command_result& result) -> void {
    if (const auto* create = std::get_if<spawn_vessel_command>(&command)) {
        if (!allowed_control_modes.spectator) {
            result.status = command_status::building_disabled;
            return;
        }
        if (m_vessels.size() >= k_max_vessels || std::ranges::any_of(m_vessels, [=](const auto& pair) { return pair.second.owner == player; })) {
            result.status = command_status::vessel_limit;
            return;
        }
        if (!m_next_vessel)
            throw std::overflow_error("vessel identities exhausted");
        const auto group   = std::make_shared<structure_rigid_group>();
        auto&      physics = request_physics();
        if (m_vessels.empty())
            physics.rebase_world_origin(create->position);
        if (glm::length(create->position - physics.world_origin()) > 32768.0) {
            result.status = command_status::outside_physics_area;
            return;
        }
        const glm::quat rotation{1, 0, 0, 0};
        if (placement_blocked(0, group->parts.front(), create->position, rotation)) {
            result.status = command_status::occupied_space;
            return;
        }
        const auto shape = group_shape(*group);
        const auto body  = physics.create_rigid_body_world(shape, shape->GetMassProperties().mMass, create->position, rotation);
        if (!body)
            throw std::runtime_error("could not create vessel rigid body");
        result.vessel = m_next_vessel++;
        m_vessels.emplace(result.vessel, simulated_vessel{.owner = player, .body = body, .group = group});
        return;
    }
    std::visit([&](const auto& edit) {
        if constexpr (requires { edit.vessel; }) {
            using T          = std::decay_t<decltype(edit)>;
            result.vessel    = edit.vessel;
            const auto found = m_vessels.find(edit.vessel);
            if (found == m_vessels.end()) {
                result.status = command_status::unknown_vessel;
                return;
            }
            auto& vessel = found->second;
            if (vessel.owner != player) {
                result.status = command_status::not_owner;
                return;
            }
            if constexpr (std::is_same_v<T, control_vessel_command>) {
                if (!allowed_control_modes.may_pilot(player, vessel.owner)) {
                    result.status = command_status::piloting_disabled;
                    return;
                }
                vessel.throttle      = edit.throttle;
                vessel.control_until = m_simulation_time + 0.25;
            } else if constexpr (std::is_same_v<T, despawn_vessel_command>) {
                if (!allowed_control_modes.spectator) {
                    result.status = command_status::building_disabled;
                    return;
                }
                m_physics->destroy(vessel.body);
                m_vessels.erase(found);
            } else {
                if (!allowed_control_modes.spectator) {
                    result.status = command_status::building_disabled;
                    return;
                }
                if (edit.revision != vessel.group->revision || edit.revision == UINT32_MAX) {
                    result.status = command_status::stale_layout;
                    return;
                }
                auto group = std::make_shared<structure_rigid_group>(*vessel.group);
                ++group->revision;
                if constexpr (std::is_same_v<T, weld_part_command>) {
                    auto part     = edit.part;
                    part.rotation = glm::normalize(part.rotation);
                    if (!can_weld(*group, part)) {
                        result.status = command_status::invalid_weld;
                        return;
                    }
                    const auto pose = m_physics->get_world_transform(vessel.body);
                    if (placement_blocked(edit.vessel, part, pose.position, pose.rotation)) {
                        result.status = command_status::occupied_space;
                        return;
                    }
                    part.id = group->revision;
                    group->parts.push_back(part);
                } else {
                    const auto part = std::ranges::find(group->parts, edit.part, &structure_part::id);
                    if (part == group->parts.end() ||
                        std::ranges::any_of(group->parts, [&](const auto& p) { return p.welded_to == edit.part; })) {
                        result.status = command_status::part_required;
                        return;
                    }
                    if (group->parts.size() == 1) {
                        m_physics->destroy(vessel.body);
                        m_vessels.erase(found);
                        return;
                    }
                    group->parts.erase(part);
                }
                const auto shape = group_shape(*group);
                m_physics->replace_dynamic_shape(vessel.body, shape);
                vessel.group = std::move(group);
            }
        }
    },
               command);
}

auto game_state::step_vessels(float dt) -> void {
    perf_zone_cpu zone("vessel:physics");
    m_simulation_time += dt;
    for (auto& [id, vessel] : m_vessels) {
        {
            std::scoped_lock lock(m_command_mutex);
            if (!m_players.contains(vessel.owner))
                vessel.throttle = 0;
        }
        if (m_simulation_time <= vessel.control_until && vessel.throttle > 0) {
            for (const auto& part : vessel.group->parts) {
                const auto& def = part_definition(part.kind);
                if (def.thrust != glm::vec3{})
                    m_physics->apply_local_force(vessel.body, part.rotation * def.thrust * vessel.throttle, part.position + part.rotation * def.application_point);
            }
        }
    }
    if (m_physics)
        m_physics->step(dt);
    publish_vessels();
}

auto game_state::publish_vessels() -> void {
    vessel_snapshot snapshot{.tick = tick_number(), .time = m_simulation_time};
    for (const auto& [id, vessel] : m_vessels) {
        const auto pose              = m_physics->get_world_transform(vessel.body);
        const auto [linear, angular] = m_physics->velocities(vessel.body);
        snapshot.vessels.push_back({id, vessel.owner, pose.position, pose.rotation, linear, angular, vessel.group->revision, vessel.group});
    }
    std::ranges::sort(snapshot.vessels, {}, &vessel_state::id);
    std::scoped_lock lock(m_command_mutex);
    m_vessel_snapshot = std::move(snapshot);
}

auto game_state::save_vessels() const -> vessel_checkpoint {
    std::scoped_lock  lock(m_command_mutex);
    vessel_checkpoint out{m_tick, m_next_vessel, m_next_player, m_simulation_time, m_physics ? m_physics->world_origin() : glm::dvec3{}};
    for (const auto& v : m_vessel_snapshot.vessels) {
        auto       key        = m_owner_keys.find(v.owner);
        const auto credential = key == m_owner_keys.end() ? owner_key{} : key->second;
        out.vessels.push_back({v.id, v.owner, credential, v.position, v.rotation, v.linear_velocity, v.angular_velocity, *v.group});
    }
    return out;
}

auto game_state::restore_world(const vessel_checkpoint& saved, std::span<const terrain_system::terrain_edit> edits) -> void {
    if (m_replica || m_tick || m_terrain_world.edit_revision() || !m_vessels.empty() || !m_players.empty())
        throw std::logic_error("restore requires an inactive authority");
    if (!saved.next_player || !saved.next_vessel || saved.tick == UINT64_MAX ||
        !std::isfinite(saved.time) || saved.time < 0 || !std::isfinite(glm::length(saved.physics_origin)))
        throw std::runtime_error("invalid saved simulation clocks or IDs");
    vessel_snapshot     poses{.tick = saved.tick, .time = saved.time};
    std::set<owner_key> keys;
    std::set<player_id> owners;
    for (const auto& v : saved.vessels) {
        if (v.id >= saved.next_vessel || v.owner >= saved.next_player || (v.credential != owner_key{} && !keys.insert(v.credential).second) || !owners.insert(v.owner).second || !valid_structure(v.group))
            throw std::runtime_error("invalid saved vessel identity or welds");
        structure_rigid_group assembled;
        for (size_t i = 1; i < v.group.parts.size(); ++i) {
            const auto& part = v.group.parts[i];
            if (!can_weld(assembled, part))
                throw std::runtime_error("saved part has an invalid weld");
            assembled.parts.push_back(part);
        }
        poses.vessels.push_back({v.id, v.owner, v.position, v.rotation, v.linear_velocity, v.angular_velocity, v.group.revision});
    }
    if (!valid_vessel_snapshot(poses))
        throw std::runtime_error("invalid saved vessel motion");
    if (!saved.vessels.empty()) {
        auto& physics = request_physics();
        if (!physics.rebase_world_origin(saved.physics_origin))
            throw std::runtime_error("invalid saved physics origin");
        for (const auto& v : saved.vessels) {
            auto group = std::make_shared<structure_rigid_group>(v.group);
            auto shape = group_shape(*group);
            auto body  = physics.create_rigid_body_world(shape, shape->GetMassProperties().mMass, v.position, v.rotation, v.linear_velocity);
            if (!body)
                throw std::runtime_error("could not restore vessel body");
            physics.set_angular_velocity(body, v.angular_velocity);
            if (v.credential != owner_key{})
                m_owner_keys.emplace(v.owner, v.credential);
            m_vessels.emplace(v.id, simulated_vessel{.owner = v.owner, .body = body, .group = std::move(group)});
        }
    }
    for (const auto& edit : edits) {
        const auto id = m_terrain_world.terraform_sphere(edit.center, edit.radius, edit.operation, edit.material);
        m_regions.push_back({id, saved.tick, edit.center - glm::dvec3{edit.radius}, edit.center + glm::dvec3{edit.radius}});
    }
    m_tick            = saved.tick;
    m_simulation_time = saved.time;
    m_next_vessel     = saved.next_vessel;
    m_next_player     = saved.next_player;
    publish_vessels();
}

auto game_state::vessels() const -> vessel_snapshot {
    std::scoped_lock lock(m_command_mutex);
    return m_vessel_snapshot;
}

auto game_state::apply_server_vessels(vessel_snapshot value) -> bool {
    if (!m_replica)
        throw std::logic_error("authority cannot import client vessel state");
    if (!valid_vessel_snapshot(value) || std::ranges::any_of(value.vessels, [](const auto& v) { return !v.group || v.group->revision != v.layout_revision; }))
        throw std::invalid_argument("invalid vessel snapshot");
    std::scoped_lock lock(m_command_mutex);
    if (m_closed || (!m_vessel_history.empty() && (value.tick <= m_vessel_snapshot.tick || value.time <= m_vessel_snapshot.time)))
        return false;
    m_tick            = value.tick;
    m_vessel_snapshot = value;
    m_vessel_history.push_back(std::move(value));
    while (m_vessel_history.size() > 32)
        m_vessel_history.pop_front();
    return true;
}

auto game_state::sample_vessels(double server_time) const -> std::vector<vessel_state> {
    if (!std::isfinite(server_time))
        throw std::invalid_argument("invalid vessel presentation time");
    std::scoped_lock lock(m_command_mutex);
    if (m_vessel_history.empty())
        return m_vessel_snapshot.vessels;
    for (size_t i = 1; i < m_vessel_history.size(); ++i)
        if (server_time <= m_vessel_history[i].time) {
            const auto poses  = interpolate_vessels(m_vessel_history[i - 1], m_vessel_history[i], server_time);
            auto       result = m_vessel_snapshot.vessels;
            for (auto& vessel : result) {
                const auto found = std::ranges::lower_bound(poses, vessel.id, {}, &vessel_state::id);
                if (found != poses.end() && found->id == vessel.id && found->layout_revision == vessel.layout_revision)
                    vessel = *found;
            }
            return result;
        }
    return m_vessel_snapshot.vessels;
}
