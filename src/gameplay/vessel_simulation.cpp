#include "gameplay/game_content.hpp"
#include "gameplay/game_state.hpp"
#include "perf/zone_marker.hpp"
#include "utils/serial/binary.hpp"

#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/StaticCompoundShape.h>
#include <set>

namespace {
auto hull_shapes(const part_geometry& geometry, float density) -> std::vector<JPH::RefConst<JPH::Shape>> {
    std::vector<JPH::RefConst<JPH::Shape>> shapes;
    for (const auto& piece : geometry.pieces) {
        JPH::Array<JPH::Vec3> points;
        for (auto p : piece.vertices)
            points.emplace_back(p.x, p.y, p.z);
        JPH::ConvexHullShapeSettings hull(points, 0.01f);
        hull.mDensity    = density;
        const auto child = hull.Create();
        if (child.HasError())
            throw std::logic_error(child.GetError().c_str());
        shapes.push_back(child.Get());
    }
    return shapes;
}
// Fixed parts are built once per game data, which stays alive for the whole process; parts with
// parameters are built with their vessel.
auto part_shapes(const structure_part& part) -> std::vector<JPH::RefConst<JPH::Shape>> {
    const auto& definition = part_definition(part.kind);
    if (definition.shape.kind)
        return hull_shapes(*part_geometry_of(part), definition.density);
    static std::mutex                                                                                  mutex;
    static std::map<const compiled_game_content*, std::vector<std::vector<JPH::RefConst<JPH::Shape>>>> v_by_content;
    const auto&                                                                                        content = game_content();
    std::scoped_lock                                                                                   lock(mutex);
    auto [found, wz_new] = v_by_content.try_emplace(&content);
    if (wz_new) {
        found->second.resize(content.parts.size());
        for (size_t i = 0; i < content.parts.size(); ++i)
            if (const auto& fixed = content.parts[i]; !fixed.shape.kind)
                found->second[i] = hull_shapes(*fixed.geometry, fixed.density);
    }
    return found->second.at(part.kind.value);
}
auto group_shape(const structure_rigid_group& group) -> JPH::RefConst<JPH::Shape> {
    JPH::StaticCompoundShapeSettings compound;
    for (const auto& part : group.parts) {
        for (const auto& child : part_shapes(part)) {
            const auto p = part.position;
            const auto q = part.rotation;
            compound.AddShape({p.x, p.y, p.z}, {q.x, q.y, q.z, q.w}, child.GetPtr(), part.id);
        }
    }
    // Pipes and shafts are solid: a capsule per stretch, as dense as gives their mass by length.
    for (const auto& connection : group.connections) {
        const auto& kind = connection_kind_definition_of(connection_kind_of(group, connection));
        if (kind.form == connection_form::cable)
            continue;
        const auto points = connection_curve(group, connection);
        for (size_t i = 1; i < points.size(); ++i) {
            const float length = glm::distance(points[i - 1], points[i]);
            if (length < 1e-4f)
                continue;
            const float               r = kind.radius;
            JPH::CapsuleShapeSettings capsule(length * 0.5f, r);
            capsule.mDensity = kind.linear_density * length / (glm::pi<float>() * r * r * (length + 4.f / 3.f * r));
            const auto child = capsule.Create();
            if (child.HasError())
                throw std::logic_error(child.GetError().c_str());
            const auto c = (points[i - 1] + points[i]) * 0.5f;
            const auto u = (points[i] - points[i - 1]) / length;
            const auto a = glm::cross(glm::vec3{0, 1, 0}, u);
            const auto q = u.y < -0.9999f ? glm::quat{0, 1, 0, 0} : glm::normalize(glm::quat{1 + u.y, a.x, a.y, a.z});
            compound.AddShape({c.x, c.y, c.z}, {q.x, q.y, q.z, q.w}, child.Get().GetPtr(), 0);
        }
    }
    auto shape = compound.Create();
    if (shape.HasError())
        throw std::logic_error(shape.GetError().c_str());
    return shape.Get();
}
auto vessel_mass(const JPH::Shape& shape, const structure_rigid_group& group) -> float { return shape.GetMassProperties().mMass + cable_mass(group); }
}

auto game_state::request_world(group_sim_physics& physics) -> physics_world& {
    if (m_replica)
        throw std::logic_error("a client replica cannot own simulation physics");
    if (!physics.world) {
        physics.world = std::make_unique<physics_world>();
        physics.world->initialize();
    }
    return *physics.world;
}

auto game_state::find_vessel(vessel_id id) -> located_vessel {
    for (auto& tick_group : m_v_group_sim_tick)
        for (auto& physics : tick_group.v_group_sim_physics)
            if (const auto found = physics.vessels.find(id); found != physics.vessels.end())
                return {&physics, &found->second};
    return {};
}

auto game_state::vessel_count() const -> size_t {
    size_t count{};
    for (const auto& tick_group : m_v_group_sim_tick)
        for (const auto& physics : tick_group.v_group_sim_physics)
            count += physics.vessels.size();
    return count;
}

auto game_state::placement_blocked(const group_sim_physics& physics, vessel_id ignore, const structure_part& part, glm::dvec3 origin, glm::quat rotation) const -> bool {
    for (const auto& [id, other] : physics.vessels) {
        if (id == ignore)
            continue;
        const auto pose = physics.world->get_world_transform(other.body);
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
        if (vessel_count() >= engine.vessels) {
            result.status = command_status::vessel_limit;
            return;
        }
        if (!m_next_vessel)
            throw std::overflow_error("vessel identities exhausted");
        const auto      group   = std::make_shared<structure_rigid_group>();
        auto&           target  = group_sim_for(create->position, structure_radius(*group) + k_influence_margin, {});
        auto&           physics = *target.world;
        const glm::quat rotation{1, 0, 0, 0};
        if (placement_blocked(target, 0, group->parts.front(), create->position, rotation)) {
            result.status = command_status::occupied_space;
            return;
        }
        const auto shape = group_shape(*group);
        const auto body  = physics.create_rigid_body_world(shape, vessel_mass(*shape, *group), create->position, rotation);
        if (!body)
            throw std::runtime_error("could not create vessel rigid body");
        result.vessel = m_next_vessel++;
        target.vessels.emplace(result.vessel, simulated_vessel{.faction = faction_of_player(player), .body = body, .group = group});
        return;
    }
    std::visit([&](const auto& edit) {
        if constexpr (requires { edit.vessel; } && !std::is_same_v<std::decay_t<decltype(edit)>, operate_station_command>) {
            using T                          = std::decay_t<decltype(edit)>;
            result.vessel                    = edit.vessel;
            const auto [p_physics, p_vessel] = find_vessel(edit.vessel);
            if (!p_vessel) {
                result.status = command_status::unknown_vessel;
                return;
            }
            auto& physics = *p_physics;
            auto& vessel  = *p_vessel;
            if (vessel.faction != faction_of_player(player)) {
                result.status = command_status::not_owner;
                return;
            }
            if constexpr (std::is_same_v<T, control_vessel_command>) {
                if (!allowed_control_modes.piloting) {
                    result.status = command_status::piloting_disabled;
                    return;
                }
                vessel.throttle      = edit.throttle;
                vessel.control_until = m_tick_game_head + engine.tick_game_per_second / 4;
            } else if constexpr (std::is_same_v<T, despawn_vessel_command>) {
                if (!allowed_control_modes.spectator) {
                    result.status = command_status::building_disabled;
                    return;
                }
                physics.world->destroy(vessel.body);
                physics.vessels.erase(edit.vessel);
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
                    if (group->parts.size() >= engine.parts_per_vessel || !can_weld(*group, part)) {
                        result.status = command_status::invalid_weld;
                        return;
                    }
                    const auto pose = physics.world->get_world_transform(vessel.body);
                    if (placement_blocked(physics, edit.vessel, part, pose.position, pose.rotation)) {
                        result.status = command_status::occupied_space;
                        return;
                    }
                    part.id = group->revision;
                    group->parts.push_back(part);
                } else if constexpr (std::is_same_v<T, remove_part_command>) {
                    const auto part = std::ranges::find(group->parts, edit.part, &structure_part::id);
                    if (part == group->parts.end() ||
                        std::ranges::any_of(group->parts, [&](const auto& p) { return p.welded_to == edit.part; })) {
                        result.status = command_status::part_required;
                        return;
                    }
                    if (group->parts.size() == 1) {
                        physics.world->destroy(vessel.body);
                        physics.vessels.erase(edit.vessel);
                        return;
                    }
                    group->parts.erase(part);
                    std::erase_if(group->connections, [&](const auto& connection) { return connection.ends[0].part == edit.part || connection.ends[1].part == edit.part; });
                } else if constexpr (std::is_same_v<T, connect_sockets_command>) {
                    if (check_connection(*group, edit.connection, engine.connections_per_vessel) != connection_problem::none) {
                        result.status = command_status::invalid_connection;
                        return;
                    }
                    group->connections.push_back(edit.connection);
                } else {
                    const auto found = std::ranges::find_if(group->connections, [&](const auto& connection) { return std::ranges::contains(connection.ends, edit.socket); });
                    if (found == group->connections.end()) {
                        result.status = command_status::unknown_connection;
                        return;
                    }
                    group->connections.erase(found);
                }
                const auto shape = group_shape(*group);
                physics.world->replace_dynamic_shape(vessel.body, shape);
                if (const float cables = cable_mass(*group); cables > 0)
                    physics.world->set_mass(vessel.body, shape->GetMassProperties().mMass + cables);
                vessel.group = std::move(group);
            }
        }
    },
               command);
}

auto game_state::publish_vessels() -> void {
    vessel_snapshot snapshot{.tick = tick_game_head()};
    for (const auto& tick_group : m_v_group_sim_tick) {
        snapshot.groups_sim_tick.push_back({tick_group.id, tick_group.tick});
        for (const auto& physics : tick_group.v_group_sim_physics) {
            snapshot.groups_sim_physics.push_back({physics.id, tick_group.id, physics.world ? physics.world->origin_velocity() : glm::dvec3{}});
            for (const auto& [id, vessel] : physics.vessels) {
                const auto pose              = physics.world->get_world_transform(vessel.body);
                const auto [linear, angular] = physics.world->velocities(vessel.body);
                snapshot.vessels.push_back({id, vessel.faction, pose.position, pose.rotation, linear, angular, vessel.group->revision, vessel.group, tick_group.id, physics.id, vessel.carrier});
            }
            for (const auto& [id, walker] : physics.character_walkers) {
                const auto position = physics.world->get_world_transform(walker.body).position;
                glm::vec3  carrier_position{};
                if (const auto carrier = physics.vessels.find(walker.carrier); carrier != physics.vessels.end()) {
                    const auto pose  = physics.world->get_world_transform(carrier->second.body);
                    carrier_position = glm::conjugate(pose.rotation) * glm::vec3{position - pose.position};
                }
                snapshot.character_walkers.push_back({
                    .id                 = id,
                    .faction            = walker.faction,
                    .player             = walker.player,
                    .carrier            = walker.carrier,
                    .position           = position,
                    .linear_velocity    = physics.world->velocities(walker.body).first,
                    .carrier_position   = carrier_position,
                    .reference          = character_walker_reference(physics, walker),
                    .look               = walker.look,
                    .stance             = glm::normalize(glm::conjugate(character_walker_reference(physics, walker)) * walker.stance),
                    .reference_epoch    = walker.reference_epoch,
                    .grounded           = walker.grounded,
                    .group_sim_tick     = tick_group.id,
                    .group_sim_physics  = physics.id,
                    .inventory_revision = walker.inventory_revision,
                    .station_vessel     = walker.station_vessel,
                    .station_part       = walker.station_part,
                    .inventories        = walker.inventories,
                });
            }
            for (const auto& [id, crate] : physics.cargo_crates) {
                const auto pose              = physics.world->get_world_transform(crate.body);
                const auto [linear, angular] = physics.world->velocities(crate.body);
                cargo_crate_state state{.id = id, .carrier = crate.carrier, .position = pose.position, .rotation = pose.rotation, .linear_velocity = linear, .angular_velocity = angular, .group_sim_tick = tick_group.id, .group_sim_physics = physics.id, .inventory_revision = crate.inventory_revision, .inventories = crate.inventories};
                if (const auto carrier = physics.vessels.find(crate.carrier); carrier != physics.vessels.end()) {
                    const auto frame       = physics.world->get_world_transform(carrier->second.body);
                    state.carrier_position = glm::conjugate(frame.rotation) * glm::vec3{pose.position - frame.position};
                    state.carrier_rotation = glm::normalize(glm::conjugate(frame.rotation) * pose.rotation);
                }
                snapshot.cargo_crates.push_back(state);
            }
        }
    }
    std::ranges::sort(snapshot.groups_sim_physics, {}, &group_sim_physics_state::id);
    std::ranges::sort(snapshot.vessels, {}, &vessel_state::id);
    std::ranges::sort(snapshot.character_walkers, {}, &character_walker_state::id);
    std::ranges::sort(snapshot.cargo_crates, {}, &cargo_crate_state::id);
    std::scoped_lock lock(m_command_mutex);
    m_vessel_snapshot = std::move(snapshot);
}

auto game_state::hash_state() const -> uint64_t {
    uint64_t   hash = 0xcbf29ce484222325ULL;
    const auto mix  = [&](const auto& value) {
        static_assert(std::is_trivially_copyable_v<std::decay_t<decltype(value)>>);
        const auto* bytes = reinterpret_cast<const unsigned char*>(&value);
        for (size_t i = 0; i < sizeof value; ++i)
            hash = (hash ^ bytes[i]) * 0x100000001b3ULL;
    };
    const auto mix_inventories = [&](const std::vector<inventory_instance>& inventories) {
        for (const auto byte : serial::to_binary(inventories))
            mix(byte);
    };
    std::scoped_lock lock(m_command_mutex);
    mix(m_tick_game_head);
    mix(m_next_item);
    for (const auto& tick_group : m_v_group_sim_tick) {
        mix(tick_group.id);
        mix(tick_group.tick);
        for (const auto& physics : tick_group.v_group_sim_physics) {
            mix(physics.id);
            if (!physics.world)
                continue;
            mix(physics.world->world_origin());
            mix(physics.world->origin_velocity());
            for (const auto& [id, vessel] : physics.vessels) {
                const auto pose              = physics.world->get_world_transform(vessel.body);
                const auto [linear, angular] = physics.world->velocities(vessel.body);
                mix(id);
                mix(vessel.faction);
                mix(vessel.throttle);
                mix(vessel.control_until);
                mix(vessel.group->revision);
                mix(pose.position);
                mix(pose.rotation);
                mix(linear);
                mix(angular);
                mix(vessel.carrier);
                mix(vessel.support_debt);
                for (const auto& [part, progress] : vessel.drill_progress) {
                    mix(part);
                    mix(progress);
                }
            }
            for (const auto& [id, walker] : physics.character_walkers) {
                const auto pose              = physics.world->get_world_transform(walker.body);
                const auto [linear, angular] = physics.world->velocities(walker.body);
                mix(id);
                mix(walker.faction);
                mix(walker.player);
                mix(walker.carrier);
                mix(walker.support_debt);
                mix(walker.look);
                mix(walker.stance);
                mix(walker.reference_epoch);
                mix(walker.move);
                mix(walker.control_until);
                mix(walker.grounded);
                mix(walker.inventory_revision);
                mix(walker.station_vessel);
                mix(walker.station_part);
                if (walker.extract || walker.extract_progress) {
                    mix(walker.extract.value_or(deposit_id{}));
                    mix(walker.extract_progress);
                }
                mix_inventories(*walker.inventories);
                mix(pose.position);
                mix(pose.rotation);
                mix(linear);
            }
            for (const auto& [id, crate] : physics.cargo_crates) {
                const auto pose              = physics.world->get_world_transform(crate.body);
                const auto [linear, angular] = physics.world->velocities(crate.body);
                mix(id);
                mix(crate.carrier);
                mix(crate.support_debt);
                mix(crate.inventory_revision);
                mix_inventories(*crate.inventories);
                mix(pose.position);
                mix(pose.rotation);
                mix(linear);
                mix(angular);
            }
        }
    }
    for (const auto& [id, state] : m_deposits) {
        mix(id);
        mix(state.taken);
        mix(state.revision);
    }
    return hash;
}

auto game_state::save_vessels() const -> vessel_checkpoint {
    std::scoped_lock  lock(m_command_mutex);
    vessel_checkpoint out{.tick                  = m_tick_game_head,
                          .next_vessel           = m_next_vessel,
                          .next_player           = m_next_player,
                          .next_character_walker = m_next_character_walker,
                          .next_cargo_crate      = m_next_cargo_crate,
                          .next_item             = m_next_item,
                          .next_group_sim        = m_next_group_sim};
    for (const auto& tick_group : m_v_group_sim_tick)
        if (const auto& world = tick_group.v_group_sim_physics.front().world)
            out.groups_sim.push_back({tick_group.id, world->world_origin(), world->origin_velocity()});
    out.next_faction = m_next_faction;
    for (const auto& [id, registered] : m_registered_players)
        out.players.push_back({id, registered.identity, registered.faction});
    for (const auto& [id, faction] : m_player_factions)
        out.factions.push_back({id, faction.name, faction.stances});
    out.faction_invitations.assign(m_faction_invitations.begin(), m_faction_invitations.end());
    for (const auto& v : m_vessel_snapshot.vessels)
        out.vessels.push_back({v.id, v.group_sim_tick, v.faction, v.position, v.rotation, v.linear_velocity, v.angular_velocity, *v.group});
    for (const auto& w : m_vessel_snapshot.character_walkers)
        out.character_walkers.push_back({w.id, w.group_sim_tick, w.faction, w.player, w.position, w.linear_velocity, glm::normalize(w.reference * w.look), *w.inventories, w.station_vessel, w.station_part});
    for (const auto& c : m_vessel_snapshot.cargo_crates)
        out.cargo_crates.push_back({c.id, c.group_sim_tick, c.position, c.rotation, c.linear_velocity, c.angular_velocity, *c.inventories});
    for (const auto& [id, state] : m_deposits)
        out.deposits.push_back({id, state.taken, state.revision});
    return out;
}

auto game_state::restore_world(const vessel_checkpoint& saved, std::span<const terrain_system::terrain_edit> edits, terrain_system::terrain_volumes volumes, terrain_system::terrain_edit_id next_edit_id) -> void {
    if (m_replica || m_tick_game_head || m_terrain_world.edit_revision() || vessel_count() || !m_players.empty() || !m_v_group_sim_tick.empty())
        throw std::logic_error("restore requires an inactive authority");
    if (!saved.next_player || !saved.next_vessel || !saved.next_character_walker || !saved.next_cargo_crate || !saved.next_item || !saved.next_group_sim || saved.next_faction < k_first_player_faction || saved.tick == UINT64_MAX)
        throw std::runtime_error("invalid saved simulation clocks or IDs");
    auto groups = saved.groups_sim;
    std::ranges::sort(groups, {}, &saved_group_sim::id);
    for (size_t i = 0; i < groups.size(); ++i)
        if (!groups[i].id || groups[i].id >= saved.next_group_sim || (i && groups[i].id == groups[i - 1].id) || !std::isfinite(glm::length(groups[i].origin)) || !std::isfinite(glm::length(groups[i].origin_velocity)))
            throw std::runtime_error("invalid saved simulation group");
    vessel_snapshot poses{.tick = saved.tick};
    for (const auto& group : groups) {
        poses.groups_sim_tick.push_back({group.id, saved.tick});
        poses.groups_sim_physics.push_back({group.id, group.id});
    }
    const auto                           npc_factions = generate_npc_factions(m_terrain_world.seed());
    std::map<faction_id, player_faction> factions;
    for (const auto& f : saved.factions)
        if (f.id < k_first_player_faction || f.id >= saved.next_faction || !valid_player_profile(f.name) || !factions.emplace(f.id, player_faction{f.name, f.stances}).second)
            throw std::runtime_error("invalid saved faction");
    const auto wz_faction = [&](faction_id id) { return factions.contains(id) || std::ranges::contains(npc_factions, id, &faction_state::id); };
    for (const auto& [id, faction] : factions)
        if (!std::ranges::is_sorted(faction.stances, {}, &faction_stance_toward::faction) ||
            !std::ranges::all_of(faction.stances, [&](const faction_stance_toward& item) { return item.faction != id && wz_faction(item.faction) && item.stance != faction_stance::neutral && item.stance < faction_stance::count; }))
            throw std::runtime_error("invalid saved faction stance");
    std::map<player_id, registered_player> players;
    std::set<player_identity>              identities;
    for (const auto& p : saved.players)
        if (!p.id || p.id >= saved.next_player || !valid_player_profile(p.identity.profile) || !factions.contains(p.faction) || !identities.insert(p.identity).second ||
            !players.emplace(p.id, registered_player{p.identity, p.faction}).second)
            throw std::runtime_error("invalid saved player");
    for (const auto& invitation : saved.faction_invitations)
        if (!factions.contains(invitation.faction) || !players.contains(invitation.player))
            throw std::runtime_error("invalid saved faction invitation");
    for (const auto& v : saved.vessels) {
        if (v.id >= saved.next_vessel || !wz_faction(v.faction) || !valid_structure(v.group))
            throw std::runtime_error("invalid saved vessel identity or welds");
        structure_rigid_group assembled;
        for (size_t i = 1; i < v.group.parts.size(); ++i) {
            const auto& part = v.group.parts[i];
            if (!can_weld(assembled, part))
                throw std::runtime_error("saved part has an invalid weld");
            assembled.parts.push_back(part);
        }
        for (const auto& connection : v.group.connections) {
            if (check_connection(assembled, connection, SIZE_MAX) != connection_problem::none)
                throw std::runtime_error("saved connection breaks the building rules");
            assembled.connections.push_back(connection);
        }
        poses.vessels.push_back({v.id, v.faction, v.position, v.rotation, v.linear_velocity, v.angular_velocity, v.group.revision, {}, v.group_sim, v.group_sim});
    }
    for (const auto& w : saved.character_walkers) {
        if (!w.id || w.id >= saved.next_character_walker || !wz_faction(w.faction) || (w.player && (!players.contains(w.player) || players.at(w.player).faction != w.faction)))
            throw std::runtime_error("invalid saved character identity");
        poses.character_walkers.push_back({.id = w.id, .faction = w.faction, .player = w.player, .position = w.position, .linear_velocity = w.linear_velocity, .look = w.look, .group_sim_tick = w.group_sim, .group_sim_physics = w.group_sim});
    }
    for (const auto& c : saved.cargo_crates) {
        if (!c.id || c.id >= saved.next_cargo_crate)
            throw std::runtime_error("invalid saved crate identity");
        poses.cargo_crates.push_back({.id = c.id, .position = c.position, .rotation = c.rotation, .linear_velocity = c.linear_velocity, .angular_velocity = c.angular_velocity, .group_sim_tick = c.group_sim, .group_sim_physics = c.group_sim});
    }
    std::vector<item_id> item_ids;
    for (const auto& w : saved.character_walkers)
        if (!w.inventories.empty() && !valid_inventories(container_kind::character_walker, w.inventories, saved.next_item, item_ids))
            throw std::runtime_error("invalid saved character inventory");
    for (const auto& c : saved.cargo_crates)
        if (!c.inventories.empty() && !valid_inventories(container_kind::cargo_crate, c.inventories, saved.next_item, item_ids))
            throw std::runtime_error("invalid saved crate inventory");
    std::ranges::sort(item_ids);
    if (std::ranges::adjacent_find(item_ids) != item_ids.end())
        throw std::runtime_error("duplicate saved item");
    std::ranges::sort(poses.vessels, {}, &vessel_state::id);
    std::ranges::sort(poses.character_walkers, {}, &character_walker_state::id);
    if (std::ranges::adjacent_find(poses.character_walkers, {}, &character_walker_state::id) != poses.character_walkers.end())
        throw std::runtime_error("duplicate saved character");
    std::ranges::sort(poses.cargo_crates, {}, &cargo_crate_state::id);
    if (std::ranges::adjacent_find(poses.cargo_crates, {}, &cargo_crate_state::id) != poses.cargo_crates.end())
        throw std::runtime_error("duplicate saved crate");
    if (!valid_vessel_snapshot(poses))
        throw std::runtime_error("invalid saved vessel motion");
    std::map<deposit_id, taken_deposit> deposits;
    uint64_t                            deposit_revision = 0;
    for (const auto& d : saved.deposits) {
        const auto found = deposit_at(m_terrain_world.seed(), d.id);
        if (!found || !d.taken || d.taken > found->content.count || !deposits.emplace(d.id, taken_deposit{d.taken, d.revision}).second)
            throw std::runtime_error("invalid saved deposit");
        deposit_revision = std::max(deposit_revision, d.revision);
    }

    m_tick_game_head = saved.tick;
    m_next_group_sim = saved.next_group_sim;
    for (const auto& group : groups) {
        const auto wz_used = [&](const auto& actors) { return std::ranges::contains(actors, group.id, [](const auto& actor) { return actor.group_sim; }); };
        if (!wz_used(saved.vessels) && !wz_used(saved.character_walkers) && !wz_used(saved.cargo_crates))
            continue;
        auto& tick_group = m_v_group_sim_tick.emplace_back(group_sim_tick{.id = group.id, .tick = saved.tick});
        auto& physics    = request_world(tick_group.v_group_sim_physics.emplace_back(group_sim_physics{.id = group.id}));
        if (!physics.rebase_world_origin(group.origin))
            throw std::runtime_error("invalid saved physics origin");
    }
    for (const auto& v : saved.vessels) {
        auto& target = *find_group_sim(v.group_sim);
        auto  group  = std::make_shared<structure_rigid_group>(v.group);
        auto  shape  = group_shape(*group);
        auto  body   = target.world->create_rigid_body_world(shape, vessel_mass(*shape, *group), v.position, v.rotation, v.linear_velocity);
        if (!body)
            throw std::runtime_error("could not restore vessel body");
        target.world->set_angular_velocity(body, v.angular_velocity);
        target.vessels.emplace(v.id, simulated_vessel{.faction = v.faction, .body = body, .group = std::move(group)});
    }
    for (const auto& w : saved.character_walkers) {
        auto&      target = *find_group_sim(w.group_sim);
        const auto mass   = actor_definition_of(container_kind::character_walker).mass + static_cast<float>(inventories_mass(w.inventories));
        const auto body   = target.world->create_rigid_body_world(character_walker_shape(), mass, w.position, {1, 0, 0, 0}, w.linear_velocity, true, 0.0f);
        if (!body)
            throw std::runtime_error("could not restore character body");
        target.character_walkers.emplace(w.id, simulated_character_walker{.faction = w.faction, .player = w.player, .body = body, .look = glm::normalize(w.look), .inventories = w.inventories.empty() ? empty_inventories(container_kind::character_walker) : std::make_shared<const std::vector<inventory_instance>>(w.inventories)});
    }
    // Stations are restored once every vessel exists; one that no longer resolves is dropped.
    for (const auto& w : saved.character_walkers) {
        auto& target = *find_group_sim(w.group_sim);
        auto& walker = target.character_walkers.at(w.id);
        if (w.station_vessel && station_world_position(target, w.station_vessel, static_cast<structure_part_id>(w.station_part)) &&
            std::ranges::none_of(target.character_walkers, [&](const auto& other) { return other.second.station_vessel == w.station_vessel && other.second.station_part == w.station_part; })) {
            walker.station_vessel = w.station_vessel;
            walker.station_part   = static_cast<structure_part_id>(w.station_part);
        }
    }
    for (const auto& c : saved.cargo_crates) {
        auto&      target = *find_group_sim(c.group_sim);
        const auto mass   = actor_definition_of(container_kind::cargo_crate).mass + static_cast<float>(inventories_mass(c.inventories));
        const auto body   = target.world->create_rigid_body_world(cargo_crate_shape(), mass, c.position, glm::normalize(c.rotation), c.linear_velocity);
        if (!body)
            throw std::runtime_error("could not restore crate body");
        target.world->set_angular_velocity(body, c.angular_velocity);
        target.cargo_crates.emplace(c.id, simulated_cargo_crate{.body = body, .inventories = c.inventories.empty() ? empty_inventories(container_kind::cargo_crate) : std::make_shared<const std::vector<inventory_instance>>(c.inventories)});
    }
    for (const auto& group : groups)
        if (auto* p_physics = find_group_sim(group.id))
            p_physics->world->set_origin_velocity(group.origin_velocity);
    {
        std::scoped_lock lock(m_command_mutex);
        m_registered_players = std::move(players);
        m_player_factions    = std::move(factions);
        m_faction_invitations.insert(saved.faction_invitations.begin(), saved.faction_invitations.end());
        m_next_faction = saved.next_faction;
        publish_factions();
    }
    m_deposits         = std::move(deposits);
    m_deposit_revision = deposit_revision;
    if (!next_edit_id)
        next_edit_id = edits.empty() ? 1 : edits.back().id + 1;
    m_regions = m_terrain_world.restore(edits, std::move(volumes), next_edit_id);
    for (auto& region : m_regions)
        region.tick = saved.tick;
    m_next_vessel           = saved.next_vessel;
    m_next_player           = saved.next_player;
    m_next_character_walker = saved.next_character_walker;
    m_next_cargo_crate      = saved.next_cargo_crate;
    m_next_item             = saved.next_item;
    for (auto& tick_group : m_v_group_sim_tick)
        tick_group.tick = saved.tick;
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
    if (m_closed || (!m_vessel_history.empty() && value.tick <= m_vessel_snapshot.tick))
        return false;
    m_tick_game_head  = value.tick;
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
        if (server_time <= engine.ticks_to_seconds(m_vessel_history[i].tick)) {
            const auto poses  = interpolate_vessels(m_vessel_history[i - 1], m_vessel_history[i], server_time, engine);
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
