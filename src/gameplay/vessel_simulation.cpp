#include "gameplay/game_content.hpp"
#include "gameplay/game_state.hpp"
#include "perf/zone_marker.hpp"
#include "utils/serial/binary.hpp"

#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/StaticCompoundShape.h>
#include <set>

namespace {
auto hull_shapes(const part_geometry& geometry, float density, uint8_t segment = 0) -> std::vector<JPH::RefConst<JPH::Shape>> {
    std::vector<JPH::RefConst<JPH::Shape>> shapes;
    for (size_t i = 0; i < geometry.pieces.size(); ++i) {
        if (geometry.piece_segments[i] != segment)
            continue;
        const auto&           piece = geometry.pieces[i];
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
auto part_shapes(const structure_part& part, uint8_t segment) -> std::vector<JPH::RefConst<JPH::Shape>> {
    const auto& definition = part_definition(part.kind);
    if (definition.shape.kind || part.material.qualities.lightness != k_quality_neutral)
        return hull_shapes(*part_geometry_of(part), part_density(part), segment);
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
// A connection belongs to the body of its first end's part.
auto in_body(const structure_body_map& bodies, uint32_t body, const structure_connection& connection) -> bool { return bodies.body_of(connection.ends[0].part) == body; }
auto body_shape(const structure_layout& layout, const structure_body_map& bodies, uint32_t body) -> JPH::RefConst<JPH::Shape> {
    JPH::StaticCompoundShapeSettings compound;
    for (size_t i = 0; i < bodies.v_segments.size(); ++i) {
        if (bodies.v_bodies[i] != body)
            continue;
        const auto& part = *std::ranges::lower_bound(layout.parts, bodies.v_segments[i].part, {}, &structure_part::id);
        for (const auto& child : part_shapes(part, bodies.v_segments[i].segment)) {
            const auto p = part.position;
            const auto q = part.rotation;
            compound.AddShape({p.x, p.y, p.z}, {q.x, q.y, q.z, q.w}, child.GetPtr(), part.id);
        }
    }
    // Pipes and shafts are solid: a capsule per stretch, as dense as gives their mass by length.
    for (const auto& connection : layout.connections) {
        const auto& kind = connection_kind_definition_of(connection_kind_of(layout, connection));
        if (kind.form == connection_form::cable || !in_body(bodies, body, connection))
            continue;
        const auto points = connection_curve(layout, connection);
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
auto body_cable_mass(const structure_layout& layout, const structure_body_map& bodies, uint32_t body) -> float {
    auto cabled = layout;
    std::erase_if(cabled.connections, [&](const auto& connection) { return !in_body(bodies, body, connection); });
    return cable_mass(cabled);
}
auto to_body_state(const physics_world& world, handle_rigid_body body) -> vessel_body_state {
    const auto pose              = world.get_world_transform(body);
    const auto [linear, angular] = world.velocities(body);
    return {pose.position, pose.rotation, linear, angular};
}
constexpr double k_foundation_contact = 0.1; // How far above terrain a foundation still touches it, in metres.
// A direction across the axis, for measuring angles about it.
auto             across(glm::vec3 axis) -> glm::vec3 { return glm::normalize(glm::cross(axis, std::abs(axis.x) < 0.9f ? glm::vec3{1, 0, 0} : glm::vec3{0, 0, 1})); }
}

auto game_state::body_added_mass(const simulated_vessel& vessel, uint32_t body) -> float {
    double stored{};
    if (vessel.inventories)
        for (const auto& entry : *vessel.inventories)
            if (vessel.bodies.body_of({entry.part, 0}) == body)
                stored += inventories_mass(entry.inventories);
    return body_cable_mass(*vessel.layout, vessel.bodies, body) + static_cast<float>(stored);
}

auto game_state::vessel_body_mass(const simulated_vessel& vessel, uint32_t body) -> float {
    return vessel.bodies.v_fixed[body] ? 0 : body_shape(*vessel.layout, vessel.bodies, body)->GetMassProperties().mMass + body_added_mass(vessel, body);
}

auto game_state::build_vessel_bodies(physics_world& world, simulated_vessel& vessel, const vessel_body_state& first, std::span<const vessel_body_state> others) -> void {
    vessel.bodies = map_structure_bodies(*vessel.layout);
    if (others.size() + 1 != vessel.bodies.count)
        throw std::runtime_error("vessel bodies do not match its layout");
    for (uint32_t b = 0; b < vessel.bodies.count; ++b) {
        const auto& state = b ? others[b - 1] : first;
        const auto  shape = body_shape(*vessel.layout, vessel.bodies, b);
        const auto  mass  = vessel.bodies.v_fixed[b] ? 0 : shape->GetMassProperties().mMass + body_added_mass(vessel, b);
        const auto  body  = world.create_rigid_body_world(shape, mass, state.position, state.rotation, state.linear_velocity);
        if (!body)
            throw std::runtime_error("could not create vessel rigid body");
        world.set_angular_velocity(body, state.angular_velocity);
        (b ? vessel.v_other_bodies.emplace_back() : vessel.body) = body;
    }
    link_vessel_bodies(world, vessel);
    refresh_posed_layout(world, vessel);
}

auto game_state::relayout_vessel(physics_world& world, simulated_vessel& vessel, std::shared_ptr<const structure_layout> layout, uint32_t fallback_body, glm::vec3 offset) -> void {
    struct body_source {
        physics_world::rigid_body_world_transform pose;
        physics_world::rigid_body_motion          motion;
    };
    std::vector<body_source> v_sources;
    for (uint32_t b = 0; b < vessel.bodies.count; ++b)
        v_sources.push_back({world.get_world_transform(vessel.body_handle(b)), world.motion(vessel.body_handle(b))});
    const auto            bodies = map_structure_bodies(*layout);
    std::vector<uint32_t> v_from(bodies.count, fallback_body);
    std::vector<bool>     v_found(bodies.count);
    for (size_t i = 0; i < bodies.v_segments.size(); ++i) {
        const auto body = bodies.v_bodies[i];
        const auto old  = std::ranges::lower_bound(vessel.bodies.v_segments, bodies.v_segments[i]);
        if (v_found[body] || old == vessel.bodies.v_segments.end() || *old != bodies.v_segments[i])
            continue;
        v_from[body]  = vessel.bodies.v_bodies[old - vessel.bodies.v_segments.begin()];
        v_found[body] = true;
    }
    unlink_vessel_bodies(world, vessel);
    for (const auto handle : vessel.v_other_bodies)
        world.destroy(handle);
    vessel.v_other_bodies.clear();
    vessel.layout = std::move(layout);
    vessel.bodies = bodies;
    // Each body takes the pose of the old body its parts come from, moved to the new origin, and
    // that body's velocity at its new centre of mass. Body 0 keeps its handle while it stays
    // dynamic; a body holding a foundation is static.
    for (uint32_t b = 0; b < bodies.count; ++b) {
        const auto  shape    = body_shape(*vessel.layout, bodies, b);
        const float added    = body_added_mass(vessel, b);
        const float mass     = bodies.v_fixed[b] ? 0 : shape->GetMassProperties().mMass + added;
        const auto& from     = v_sources.at(v_from[b]);
        const auto  position = from.pose.position + glm::dvec3{from.pose.rotation * offset};
        auto        handle   = vessel.body;
        if (!b && mass > 0 && world.wz_dynamic(vessel.body)) {
            world.replace_dynamic_shape(vessel.body, shape);
            if (added > 0)
                world.set_mass(vessel.body, mass);
            world.set_state(handle, position, from.pose.rotation, from.motion.linear_velocity, from.motion.angular_velocity);
        } else {
            if (!b)
                world.destroy(vessel.body);
            handle = world.create_rigid_body_world(shape, mass, position, from.pose.rotation);
            if (!handle)
                throw std::runtime_error("could not create vessel rigid body");
            (b ? vessel.v_other_bodies.emplace_back() : vessel.body) = handle;
        }
        if (mass > 0) {
            const auto center = world.motion(handle).center_of_mass;
            world.set_state(handle, position, from.pose.rotation, from.motion.linear_velocity + glm::dvec3{glm::cross(from.motion.angular_velocity, glm::vec3{center - from.motion.center_of_mass})}, from.motion.angular_velocity);
        }
    }
    link_vessel_bodies(world, vessel);
    refresh_posed_layout(world, vessel);
}

auto foundation_touches_terrain(const terrain_system::world& terrain, const structure_part& part, glm::dvec3 origin, glm::quat rotation) -> bool {
    const auto touches = [&](glm::vec3 point) { return terrain.sample_signed_distance(origin + glm::dvec3{rotation * (part.position + part.rotation * point)}) <= k_foundation_contact; };
    for (const auto& piece : part_geometry_of(part)->pieces) {
        if (std::ranges::any_of(piece.vertices, touches))
            return true;
        for (const auto& face : piece.faces) {
            glm::vec3 center{};
            for (const auto index : face)
                center += piece.vertices[index];
            if (touches(center / static_cast<float>(face.size())))
                return true;
        }
    }
    return false;
}

auto game_state::link_vessel_bodies(physics_world& world, simulated_vessel& vessel) -> void {
    std::vector<handle_rigid_body> v_handles{vessel.body};
    v_handles.insert(v_handles.end(), vessel.v_other_bodies.begin(), vessel.v_other_bodies.end());
    std::vector<std::pair<uint32_t, uint32_t>> v_joined;
    std::map<structure_part_id, float>         targets;
    for (const auto id : turning_hinges(*vessel.layout, vessel.bodies)) {
        const auto& part   = *std::ranges::lower_bound(vessel.layout->parts, id, {}, &structure_part::id);
        const auto& hinge  = *part_geometry_of(part)->hinge;
        const auto  first  = vessel.bodies.body_of({id, 0});
        const auto  second = vessel.bodies.body_of({id, 1});
        if (vessel.bodies.v_fixed[first] && vessel.bodies.v_fixed[second])
            continue;
        const auto axis   = part.rotation * hinge.axis;
        const auto handle = world.create_hinge(v_handles[first], v_handles[second], part.position + part.rotation * hinge.point, axis, across(axis), glm::radians(hinge.minimum - hinge.angle), glm::radians(hinge.maximum - hinge.angle), hinge.motor_torque);
        if (!handle)
            throw std::runtime_error("could not create a vessel hinge");
        const auto found  = vessel.hinge_targets.find(id);
        const auto target = found != vessel.hinge_targets.end() ? found->second : hinge.angle;
        world.set_hinge_target(handle, glm::radians(target - hinge.angle));
        targets[id] = target;
        vessel.v_hinges.push_back(handle);
        v_joined.emplace_back(first, second);
    }
    vessel.hinge_targets = std::move(targets);
    if (v_handles.size() > 1)
        world.exclude_collisions(v_handles, v_joined);
}

auto game_state::unlink_vessel_bodies(physics_world& world, simulated_vessel& vessel) -> void {
    for (const auto handle : vessel.v_hinges)
        world.destroy(handle);
    vessel.v_hinges.clear();
}

auto game_state::destroy_vessel_bodies(physics_world& world, simulated_vessel& vessel) -> void {
    unlink_vessel_bodies(world, vessel);
    for (const auto handle : vessel.v_other_bodies)
        world.destroy(handle);
    vessel.v_other_bodies.clear();
    world.destroy(vessel.body);
}

auto game_state::body_poses(const physics_world& world, const simulated_vessel& vessel) -> std::vector<structure_body_pose> {
    const auto                       root    = world.get_world_transform(vessel.body);
    const auto                       inverse = glm::conjugate(root.rotation);
    std::vector<structure_body_pose> poses{{}};
    for (const auto handle : vessel.v_other_bodies) {
        const auto pose = world.get_world_transform(handle);
        poses.push_back({inverse * glm::vec3{pose.position - root.position}, glm::normalize(inverse * pose.rotation)});
    }
    return poses;
}

auto game_state::refresh_posed_layout(const physics_world& world, simulated_vessel& vessel) -> void {
    vessel.posed = vessel.bodies.count < 2 ? vessel.layout : std::make_shared<const structure_layout>(posed_layout(*vessel.layout, vessel.bodies, body_poses(world, vessel)));
}

auto game_state::request_world(group_sim_physics& physics) -> physics_world& {
    if (m_replica)
        throw std::logic_error("a client replica cannot own simulation physics");
    if (!physics.world) {
        physics.world = std::make_unique<physics_world>();
        physics.world->initialize();
        float floor = std::numeric_limits<float>::max();
        for (const auto& definition : game_content().parts)
            if (definition.impact_rating > 0)
                floor = std::min(floor, definition.impact_rating);
        if (floor < std::numeric_limits<float>::max())
            physics.world->set_impact_floor(floor);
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

auto game_state::placement_blocked(const group_sim_physics& physics, vessel_id ignore, const structure_part& part, glm::dvec3 origin, glm::quat rotation, vessel_id also_ignore) const -> bool {
    for (const auto& [id, other] : physics.vessels) {
        if (id == ignore || id == also_ignore)
            continue;
        const auto pose = physics.world->get_world_transform(other.body);
        if (overlaps_structure(part, origin, rotation, *other.posed, pose.position, pose.rotation))
            return true;
    }
    return false;
}

auto game_state::builder_status(player_id player, glm::dvec3 site) -> command_status {
    if (allowed_control_modes.wz_debug_free_camera)
        return command_status::applied;
    if (!allowed_control_modes.piloting)
        return command_status::piloting_disabled;
    return builder_near(player, site) ? command_status::applied : command_status::no_builder_in_reach;
}

auto game_state::take_building_materials(player_id player, structure_part& part, glm::dvec3 site, std::vector<inventory_instance>& contents) -> command_status {
    if (rules.wz_free_construction)
        return command_status::applied;
    const auto builder = builder_near(player, site);
    if (!builder)
        return command_status::no_builder_in_reach;
    auto sources = material_sources(*builder);
    if (const auto status = take_construction_materials(sources, part, contents); status != command_status::applied)
        return status;
    for (auto& source : sources)
        if (source.wz_touched)
            commit_material_source(source);
    return command_status::applied;
}

auto game_state::apply_vessel_command(player_id player, const game_command& command, command_result& result) -> void {
    if (const auto* create = std::get_if<spawn_vessel_command>(&command)) {
        if (result.status = builder_status(player, create->position); result.status != command_status::applied)
            return;
        if (create->part.kind == game_content().loose_items) {
            result.status = command_status::not_buildable;
            return;
        }
        if (vessel_count() >= engine.vessels) {
            result.status = command_status::vessel_limit;
            return;
        }
        if (!m_next_vessel)
            throw std::overflow_error("vessel identities exhausted");
        auto       layout   = std::make_shared<structure_layout>(structure_layout{
            .parts = {{.id = 1, .kind = create->part.kind, .parameters = create->part.parameters, .wz_rigid = create->part.wz_rigid}}});
        const auto rotation = glm::normalize(create->rotation);
        const auto position = create->position + glm::dvec3{rotation * recenter_structure(*layout)};
        auto&      target   = group_sim_for(position, structure_radius(*layout) + k_vessel_group_margin, {});
        auto&      physics  = *target.world;
        if (placement_blocked(target, 0, layout->parts.front(), position, rotation)) {
            result.status = command_status::occupied_space;
            return;
        }
        if (find_module<foundation_module>(part_definition(create->part.kind)) && !foundation_touches_terrain(m_terrain_world, layout->parts.front(), position, rotation)) {
            result.status = command_status::foundation_off_ground;
            return;
        }
        std::vector<inventory_instance> contents;
        if (result.status = take_building_materials(player, layout->parts.front(), position, contents); result.status != command_status::applied)
            return;
        // Inside a compartment, it starts moving with the compartment's body.
        const auto carrier  = carrier_at(target, position);
        glm::vec3  velocity = glm::vec3{physics.origin_velocity()};
        if (const auto reading = read_carrier(target, carrier, position)) {
            const auto motion = physics.motion(reading->body);
            velocity          = glm::vec3{motion.linear_velocity} + glm::cross(motion.angular_velocity, glm::vec3{position - motion.center_of_mass});
        }
        simulated_vessel vessel{.faction = faction_of_player(player), .layout = layout, .carrier = carrier};
        if (std::ranges::any_of(contents, [](const inventory_instance& inventory) { return !inventory.content.empty(); })) {
            vessel.inventories        = std::make_shared<const vessel_contents_list>(vessel_contents_list{
                {.part = 1, .inventories = std::move(contents)}
            });
            vessel.inventory_revision = 1;
        }
        const std::vector<vessel_body_state> others(map_structure_bodies(*layout).count - 1, {.position = position, .rotation = rotation, .linear_velocity = velocity});
        build_vessel_bodies(physics, vessel, {.position = position, .rotation = rotation, .linear_velocity = velocity}, others);
        result.vessel = m_next_vessel++;
        target.vessels.emplace(result.vessel, std::move(vessel));
        return;
    }
    std::visit([&](const auto& edit) {
        if constexpr (requires { edit.vessel; } && !std::is_same_v<std::decay_t<decltype(edit)>, take_seat_command> && !std::is_same_v<std::decay_t<decltype(edit)>, pick_up_command> && !std::is_same_v<std::decay_t<decltype(edit)>, set_machine_recipe_command>) {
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
            if constexpr (std::is_same_v<T, despawn_vessel_command>) {
                if (!allowed_control_modes.wz_debug_free_camera) {
                    result.status = command_status::debug_free_camera_required;
                    return;
                }
                destroy_vessel_bodies(*physics.world, vessel);
                physics.vessels.erase(edit.vessel);
            } else {
                const auto vessel_pose = physics.world->get_world_transform(vessel.body);
                const auto part_at     = [&](structure_part_id id) {
                    const auto part = std::ranges::find(vessel.posed->parts, id, &structure_part::id);
                    return part == vessel.posed->parts.end() ? vessel_pose.position : vessel_pose.position + glm::dvec3{vessel_pose.rotation * part->position};
                };
                glm::dvec3 site = vessel_pose.position;
                if constexpr (std::is_same_v<T, weld_part_command>)
                    site = vessel_pose.position + glm::dvec3{vessel_pose.rotation * edit.part.position};
                else if constexpr (std::is_same_v<T, attach_part_command>) {
                    if (const auto loose = physics.vessels.find(edit.loose); loose != physics.vessels.end())
                        site = physics.world->get_world_transform(loose->second.body).position;
                } else if constexpr (std::is_same_v<T, remove_part_command> || std::is_same_v<T, detach_part_command>)
                    site = part_at(edit.part);
                else if constexpr (std::is_same_v<T, disconnect_socket_command>)
                    site = part_at(edit.socket.part);
                else if constexpr (std::is_same_v<T, connect_sockets_command>) {
                    const auto first = part_at(edit.connection.ends[0].part);
                    if (builder_status(player, first) == command_status::applied)
                        site = first;
                    else
                        site = part_at(edit.connection.ends[1].part);
                }
                if (result.status = builder_status(player, site); result.status != command_status::applied)
                    return;
                // Loose items lie as they are: nothing is built from them, onto them or out of them.
                const auto wz_loose_items = [](const structure_layout& layout) { return std::ranges::contains(layout.parts, game_content().loose_items, &structure_part::kind); };
                bool       wz_refused     = wz_loose_items(*vessel.layout);
                if constexpr (std::is_same_v<T, weld_part_command>)
                    wz_refused = wz_refused || edit.part.kind == game_content().loose_items;
                if constexpr (std::is_same_v<T, attach_part_command>)
                    if (const auto loose = physics.vessels.find(edit.loose); loose != physics.vessels.end())
                        wz_refused = wz_refused || wz_loose_items(*loose->second.layout);
                if (wz_refused) {
                    result.status = command_status::not_buildable;
                    return;
                }
                if (edit.revision != vessel.layout->revision || edit.revision == UINT32_MAX) {
                    result.status = command_status::stale_layout;
                    return;
                }
                auto layout = std::make_shared<structure_layout>(*vessel.layout);
                ++layout->revision;
                uint32_t                                       fallback_body{};
                // What an attached part brings along, and a detached part, once the layout is changed.
                std::optional<std::vector<inventory_instance>> attached_contents;
                std::optional<structure_part>                  detached_part;
                std::vector<inventory_instance>                detached_contents;
                vessel_body_state                              detached_state;
                if constexpr (std::is_same_v<T, weld_part_command> || std::is_same_v<T, attach_part_command>) {
                    // The part arrives in body 0's frame, against the layout as it stands, and is
                    // stored as built in the frame of the bodies it touches.
                    structure_part part;
                    if constexpr (std::is_same_v<T, attach_part_command>) {
                        const auto loose = physics.vessels.find(edit.loose);
                        if (loose == physics.vessels.end() || loose->second.layout->parts.size() != 1) {
                            result.status = command_status::not_loose;
                            return;
                        }
                        if (loose->second.faction != vessel.faction) {
                            result.status = command_status::not_owner;
                            return;
                        }
                        // Attaching may square it up against the surface it rests on, not move it.
                        const auto target = physics.world->get_world_transform(vessel.body);
                        const auto there  = physics.world->get_world_transform(loose->second.body);
                        part              = loose->second.layout->parts.front();
                        const auto now    = there.position + glm::dvec3{there.rotation * part.position};
                        part.position     = edit.position;
                        part.rotation     = glm::normalize(edit.rotation);
                        if (glm::distance(now, target.position + glm::dvec3{target.rotation * part.position}) > 0.5 ||
                            std::abs(glm::dot(glm::normalize(there.rotation * loose->second.layout->parts.front().rotation), glm::normalize(target.rotation * part.rotation))) < std::cos(glm::radians(22.5f))) {
                            result.status = command_status::invalid_weld;
                            return;
                        }
                        if (loose->second.inventories)
                            if (const auto* p_held = find_part_inventories(*loose->second.inventories, part.id))
                                attached_contents = p_held->inventories;
                    } else {
                        part          = edit.part;
                        part.rotation = glm::normalize(part.rotation);
                        part.material = {};
                    }
                    part.id          = layout->revision;
                    const auto welds = layout->parts.size() < engine.parts_per_vessel ? weld_contacts(*vessel.posed, part) : std::vector<structure_weld>{};
                    if (welds.empty()) {
                        result.status = command_status::invalid_weld;
                        return;
                    }
                    const auto pose = physics.world->get_world_transform(vessel.body);
                    vessel_id  loose{};
                    if constexpr (std::is_same_v<T, attach_part_command>)
                        loose = edit.loose;
                    if (placement_blocked(physics, edit.vessel, part, pose.position, pose.rotation, loose)) {
                        result.status = command_status::occupied_space;
                        return;
                    }
                    if (find_module<foundation_module>(part_definition(part.kind)) && !foundation_touches_terrain(m_terrain_world, part, pose.position, pose.rotation)) {
                        result.status = command_status::foundation_off_ground;
                        return;
                    }
                    const auto poses = body_poses(*physics.world, vessel);
                    fallback_body    = vessel.bodies.body_of(welds.front().ends[1]);
                    const auto& held = poses[fallback_body];
                    for (const auto& weld : welds) {
                        const auto& other = poses[vessel.bodies.body_of(weld.ends[1])];
                        if (glm::distance(other.position, held.position) > 0.01f || std::abs(glm::dot(other.rotation, held.rotation)) < 0.99999f) {
                            result.status = command_status::hinge_turned;
                            return;
                        }
                    }
                    if constexpr (std::is_same_v<T, weld_part_command>) {
                        std::vector<inventory_instance> contents;
                        if (result.status = take_building_materials(player, part, pose.position + glm::dvec3{pose.rotation * part.position}, contents); result.status != command_status::applied)
                            return;
                        if (std::ranges::any_of(contents, [](const inventory_instance& inventory) { return !inventory.content.empty(); }))
                            attached_contents = std::move(contents);
                    }
                    part.position = glm::conjugate(held.rotation) * (part.position - held.position);
                    part.rotation = glm::normalize(glm::conjugate(held.rotation) * part.rotation);
                    layout->parts.push_back(part);
                    layout->welds.insert(layout->welds.end(), welds.begin(), welds.end());
                    if (loose) {
                        destroy_vessel_bodies(*physics.world, physics.vessels.at(loose));
                        physics.vessels.erase(loose);
                    }
                } else if constexpr (std::is_same_v<T, detach_part_command>) {
                    const auto part = std::ranges::find(layout->parts, edit.part, &structure_part::id);
                    if (part == layout->parts.end()) {
                        result.status = command_status::part_required;
                        return;
                    }
                    if (layout->parts.size() == 1) {
                        result.status = command_status::already_loose;
                        return;
                    }
                    if (!can_remove(*layout, edit.part)) {
                        result.status = command_status::part_required;
                        return;
                    }
                    if (vessel_count() >= engine.vessels) {
                        result.status = command_status::vessel_limit;
                        return;
                    }
                    if (!m_next_vessel)
                        throw std::overflow_error("vessel identities exhausted");
                    const auto handle               = vessel.body_handle(vessel.bodies.body_of(edit.part));
                    const auto frame                = physics.world->get_world_transform(handle);
                    const auto motion               = physics.world->motion(handle);
                    detached_state                  = {.position = frame.position + glm::dvec3{frame.rotation * part->position}, .rotation = glm::normalize(frame.rotation * part->rotation)};
                    detached_state.linear_velocity  = glm::vec3{motion.linear_velocity} + glm::cross(motion.angular_velocity, glm::vec3{detached_state.position - motion.center_of_mass});
                    detached_state.angular_velocity = motion.angular_velocity;
                    detached_part                   = structure_part{.id = 1, .kind = part->kind, .parameters = part->parameters, .wz_rigid = part->wz_rigid, .material = part->material};
                    if (vessel.inventories)
                        if (const auto* p_held = find_part_inventories(*vessel.inventories, edit.part)) {
                            detached_contents = p_held->inventories;
                            auto kept         = *vessel.inventories;
                            std::erase_if(kept, [&](const auto& entry) { return entry.part == edit.part; });
                            vessel.inventories = std::make_shared<const vessel_contents_list>(std::move(kept));
                            ++vessel.inventory_revision;
                        }
                    fallback_body = vessel.bodies.body_of(edit.part);
                    layout->parts.erase(part);
                    std::erase_if(layout->welds, [&](const auto& weld) { return weld.ends[0].part == edit.part || weld.ends[1].part == edit.part; });
                    std::erase_if(layout->connections, [&](const auto& connection) { return connection.ends[0].part == edit.part || connection.ends[1].part == edit.part; });
                } else if constexpr (std::is_same_v<T, remove_part_command>) {
                    const auto part = std::ranges::find(layout->parts, edit.part, &structure_part::id);
                    if (part == layout->parts.end() || (layout->parts.size() > 1 && !can_remove(*layout, edit.part))) {
                        result.status = command_status::part_required;
                        return;
                    }
                    if (vessel.inventories && find_part_inventories(*vessel.inventories, edit.part)) {
                        result.status = command_status::storage_not_empty;
                        return;
                    }
                    if (layout->parts.size() == 1) {
                        destroy_vessel_bodies(*physics.world, vessel);
                        physics.vessels.erase(edit.vessel);
                        return;
                    }
                    layout->parts.erase(part);
                    std::erase_if(layout->welds, [&](const auto& weld) { return weld.ends[0].part == edit.part || weld.ends[1].part == edit.part; });
                    std::erase_if(layout->connections, [&](const auto& connection) { return connection.ends[0].part == edit.part || connection.ends[1].part == edit.part; });
                } else if constexpr (std::is_same_v<T, connect_sockets_command>) {
                    if (check_connection(*layout, edit.connection, engine.connections_per_vessel) != connection_problem::none) {
                        result.status = command_status::invalid_connection;
                        return;
                    }
                    layout->connections.push_back({.ends = edit.connection.ends});
                } else {
                    const auto found = std::ranges::find_if(layout->connections, [&](const auto& connection) { return std::ranges::contains(connection.ends, edit.socket); });
                    if (found == layout->connections.end()) {
                        result.status = command_status::unknown_connection;
                        return;
                    }
                    layout->connections.erase(found);
                }
                const auto offset = recenter_structure(*layout);
                const auto added  = layout->parts.back().id;
                relayout_vessel(*physics.world, vessel, std::move(layout), fallback_body, offset);
                if (attached_contents)
                    store_part_inventories(*physics.world, vessel, added, std::move(*attached_contents));
                if (detached_part) {
                    structure_layout built{.parts = {*detached_part}};
                    detached_state.position += glm::dvec3{detached_state.rotation * recenter_structure(built)};
                    simulated_vessel detached{.faction = vessel.faction, .layout = std::make_shared<structure_layout>(std::move(built))};
                    if (!detached_contents.empty()) {
                        detached.inventories        = std::make_shared<const vessel_contents_list>(vessel_contents_list{
                            {.part = detached_part->id, .inventories = std::move(detached_contents)}
                        });
                        detached.inventory_revision = 1;
                    }
                    const std::vector<vessel_body_state> others(map_structure_bodies(*detached.layout).count - 1, detached_state);
                    build_vessel_bodies(*physics.world, detached, detached_state, others);
                    physics.vessels.emplace(m_next_vessel++, std::move(detached));
                }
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
                auto& published              = snapshot.vessels.emplace_back(vessel_state{id, vessel.faction, pose.position, pose.rotation, linear, angular, vessel.layout->revision, vessel.layout, tick_group.id, physics.id, vessel.carrier.vessel});
                for (const auto handle : vessel.v_other_bodies)
                    published.bodies.push_back(to_body_state(*physics.world, handle));
                for (const auto [part, target] : vessel.hinge_targets)
                    published.hinges.push_back({part, target});
                published.posed              = vessel.posed;
                published.inventory_revision = vessel.inventory_revision;
                published.inventories        = vessel.inventories;
                published.commands           = vessel.commands;
                published.gas_temperature    = vessel.gas_temperature;
                published.shafts             = vessel.shafts;
                published.crafting_machines  = vessel.crafting_machines;
                published.excavators         = vessel.excavators;
            }
            for (const auto& [id, walker] : physics.character_walkers) {
                const auto position  = physics.world->get_world_transform(walker.body).position;
                const auto reading   = read_carrier(physics, walker.carrier, position);
                const auto reference = character_walker_reference(physics, walker);
                glm::vec3  carrier_position{};
                if (reading) {
                    const auto pose  = physics.world->get_world_transform(reading->body);
                    carrier_position = glm::conjugate(pose.rotation) * glm::vec3{position - pose.position};
                }
                snapshot.character_walkers.push_back({
                    .id                 = id,
                    .faction            = walker.faction,
                    .player             = walker.player,
                    .carrier            = reading ? walker.carrier.vessel : 0,
                    .carrier_body       = reading ? reading->index : 0,
                    .position           = position,
                    .linear_velocity    = physics.world->velocities(walker.body).first,
                    .carrier_position   = carrier_position,
                    .reference          = reference,
                    .look               = walker.look,
                    .stance             = glm::normalize(glm::conjugate(reference) * walker.stance),
                    .gravity            = glm::conjugate(reference) * character_walker_gravity(physics, walker),
                    .reference_epoch    = walker.reference_epoch,
                    .grounded           = walker.grounded,
                    .group_sim_tick     = tick_group.id,
                    .group_sim_physics  = physics.id,
                    .inventory_revision = walker.inventory_revision,
                    .seat_vessel        = walker.seat_vessel,
                    .seat_part          = walker.seat_part,
                    .seat_index         = walker.seat_index,
                    .held_main_hand     = walker.held_main_hand,
                    .held_off_hand      = walker.held_off_hand,
                    .extract            = walker.extract,
                    .extract_fraction   = walker.extract_fraction,
                    .action_states      = walker.action_states,
                    .inventories        = walker.inventories,
                });
            }
        }
    }
    std::ranges::sort(snapshot.groups_sim_physics, {}, &group_sim_physics_state::id);
    std::ranges::sort(snapshot.vessels, {}, &vessel_state::id);
    std::ranges::sort(snapshot.character_walkers, {}, &character_walker_state::id);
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
    const auto mix_deposit = [&](const deposit_id& id) {
        mix(id.kind);
        mix(id.x);
        mix(id.y);
        mix(id.z);
    };
    const auto mix_tree = [&](const tree_id& id) {
        mix(id.cell.x);
        mix(id.cell.y);
        mix(id.cell.z);
        mix(id.index);
    };
    const auto mix_inventories = [&](const std::vector<inventory_instance>& inventories) {
        for (const auto byte : serial::to_binary(inventories))
            mix(byte);
    };
    const auto mix_carrier = [&](const actor_carrier& carrier) {
        mix(carrier.vessel);
        mix(carrier.part);
        mix(carrier.compartment);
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
                mix(vessel.commands.pitch);
                mix(vessel.commands.yaw);
                mix(vessel.commands.roll);
                mix(vessel.commands.throttle);
                mix(vessel.commands.buoyancy);
                if (vessel.gas_temperature != 0)
                    mix(vessel.gas_temperature);
                for (const auto& [root, speed] : vessel.shafts.speeds) {
                    mix(root.part);
                    mix(root.socket);
                    mix(speed);
                }
                for (const auto& [part, angle] : vessel.shafts.winds) {
                    mix(part);
                    mix(angle);
                }
                mix(vessel.layout->revision);
                for (const auto& part : vessel.layout->parts)
                    if (part.damage != 0) {
                        mix(part.id);
                        mix(part.damage);
                    }
                for (const auto& connection : vessel.layout->connections)
                    if (connection.damage != 0) {
                        mix(connection.ends[0].part);
                        mix(connection.ends[0].socket);
                        mix(connection.damage);
                    }
                mix(pose.position);
                mix(pose.rotation);
                mix(linear);
                mix(angular);
                mix_carrier(vessel.carrier);
                mix(vessel.support_debt);
                for (const auto handle : vessel.v_other_bodies) {
                    const auto body = to_body_state(*physics.world, handle);
                    mix(body.position);
                    mix(body.rotation);
                    mix(body.linear_velocity);
                    mix(body.angular_velocity);
                }
                for (const auto [part, target] : vessel.hinge_targets) {
                    mix(part);
                    mix(target);
                }
                for (const auto& [part, progress] : vessel.drill_progress) {
                    mix(part);
                    mix(progress);
                }
                for (const auto& machine : vessel.crafting_machines) {
                    mix(machine.part);
                    mix(machine.recipe.value);
                    mix(machine.work);
                }
                for (const auto& excavator : vessel.excavators) {
                    mix(excavator.part);
                    mix(excavator.deposit.x);
                    mix(excavator.deposit.y);
                    mix(excavator.deposit.z);
                    mix(excavator.work);
                }
                if (vessel.inventory_revision) {
                    mix(vessel.inventory_revision);
                    for (const auto& entry : *vessel.inventories) {
                        mix(entry.part);
                        mix_inventories(entry.inventories);
                    }
                }
            }
            for (const auto& [id, walker] : physics.character_walkers) {
                const auto pose              = physics.world->get_world_transform(walker.body);
                const auto [linear, angular] = physics.world->velocities(walker.body);
                mix(id);
                mix(walker.faction);
                mix(walker.player);
                mix_carrier(walker.carrier);
                mix(walker.support_debt);
                mix(walker.look);
                mix(walker.stance);
                mix(walker.reference_epoch);
                mix(walker.move);
                mix(walker.control_until);
                mix(walker.grounded);
                mix(walker.inventory_revision);
                mix(walker.seat_vessel);
                mix(walker.seat_part);
                mix(walker.seat_index);
                if (walker.seat_inputs != seat_input_values{}) {
                    for (const auto axis : walker.seat_inputs.axes)
                        mix(axis);
                    mix(walker.seat_inputs.buttons);
                }
                if (walker.extract || walker.extract_progress) {
                    if (const auto* p_deposit = walker.extract ? std::get_if<deposit_id>(&*walker.extract) : nullptr)
                        mix_deposit(*p_deposit);
                    else if (const auto* p_tree = walker.extract ? std::get_if<tree_id>(&*walker.extract) : nullptr)
                        mix_tree(*p_tree);
                    else if (const auto* p_chopped = walker.extract ? std::get_if<chopped_part>(&*walker.extract) : nullptr) {
                        mix(p_chopped->vessel);
                        mix(p_chopped->part);
                    } else if (walker.extract) {
                        mix(walker.extract->index());
                        mix(std::get<repaired_part>(*walker.extract).vessel);
                        mix(std::get<repaired_part>(*walker.extract).part);
                    }
                    mix(walker.extract_progress);
                }
                for (const auto& held : {walker.held_main_hand, walker.held_off_hand})
                    if (held) {
                        mix(held->inventory.container.kind);
                        mix(held->inventory.container.id);
                        mix(held->inventory.index);
                        mix(held->kind.value);
                    }
                for (const auto& entry : walker.action_states) {
                    mix(entry.state.value);
                    mix(entry.tick_entered);
                }
                mix_inventories(*walker.inventories);
                mix(pose.position);
                mix(pose.rotation);
                mix(linear);
            }
        }
    }
    for (const auto& [id, state] : m_deposits) {
        mix(id);
        mix(state.taken);
        mix(state.revision);
    }
    for (const auto& [id, state] : m_trees) {
        mix_tree(id);
        mix(state.snapped);
        mix(state.revision);
        mix(state.wz_felled);
    }
    return hash;
}

auto game_state::save_vessels() const -> vessel_checkpoint {
    std::scoped_lock  lock(m_command_mutex);
    vessel_checkpoint out{.tick                  = m_tick_game_head,
                          .next_vessel           = m_next_vessel,
                          .next_player           = m_next_player,
                          .next_character_walker = m_next_character_walker,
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
        out.vessels.push_back({v.id, v.group_sim_tick, v.faction, v.position, v.rotation, v.linear_velocity, v.angular_velocity, *v.layout, v.bodies, v.hinges, v.inventories ? *v.inventories : vessel_contents_list{}, v.commands, v.gas_temperature, v.shafts, v.crafting_machines, v.excavators});
    for (const auto& w : m_vessel_snapshot.character_walkers)
        out.character_walkers.push_back({w.id, w.group_sim_tick, w.faction, w.player, w.position, w.linear_velocity, glm::normalize(w.reference * w.look), *w.inventories, w.seat_vessel, w.seat_part, w.seat_index, w.action_states, w.held_main_hand, w.held_off_hand, w.extract});
    for (const auto& [id, state] : m_deposits)
        out.deposits.push_back({id, state.taken, state.revision});
    for (const auto& [id, state] : m_trees)
        out.trees.push_back({id, state.snapped, state.revision, state.wz_felled});
    return out;
}

auto game_state::restore_world(const vessel_checkpoint& saved, std::span<const terrain_system::terrain_edit> edits, terrain_system::terrain_volumes volumes, terrain_system::terrain_edit_id next_edit_id) -> void {
    if (m_replica || m_tick_game_head || m_terrain_world.edit_revision() || vessel_count() || !m_players.empty() || !m_v_group_sim_tick.empty())
        throw std::logic_error("restore requires an inactive authority");
    if (!saved.next_player || !saved.next_vessel || !saved.next_character_walker || !saved.next_item || !saved.next_group_sim || saved.next_faction < k_first_player_faction || saved.tick == UINT64_MAX)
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
        if (v.id >= saved.next_vessel || (v.faction && !wz_faction(v.faction)) || !valid_structure(v.layout))
            throw std::runtime_error("invalid saved vessel identity or welds");
        if (!valid_welds(v.layout))
            throw std::runtime_error("saved part has an invalid weld");
        const auto bodies = map_structure_bodies(v.layout);
        const auto hinges = turning_hinges(v.layout, bodies);
        if (bodies.count != v.bodies.size() + 1 || v.hinges.size() > hinges.size())
            throw std::runtime_error("saved vessel bodies do not match its layout");
        for (const auto& saved_hinge : v.hinges) {
            const auto& part  = *std::ranges::lower_bound(v.layout.parts, saved_hinge.part, {}, &structure_part::id);
            const auto  hinge = std::ranges::contains(hinges, saved_hinge.part) ? part_geometry_of(part)->hinge : std::nullopt;
            if (!hinge || !(saved_hinge.target >= hinge->minimum && saved_hinge.target <= hinge->maximum))
                throw std::runtime_error("invalid saved hinge target");
        }
        auto assembled = v.layout;
        assembled.connections.clear();
        for (const auto& connection : v.layout.connections) {
            if (check_connection(assembled, connection, SIZE_MAX) != connection_problem::none || !(connection.damage >= 0 && connection.damage < 1))
                throw std::runtime_error("saved connection breaks the building rules");
            assembled.connections.push_back(connection);
        }
        poses.vessels.push_back({v.id, v.faction, v.position, v.rotation, v.linear_velocity, v.angular_velocity, v.layout.revision, {}, v.group_sim, v.group_sim, 0, v.bodies, v.hinges});
    }
    for (const auto& w : saved.character_walkers) {
        if (!w.id || w.id >= saved.next_character_walker || !wz_faction(w.faction) || (w.player && (!players.contains(w.player) || players.at(w.player).faction != w.faction)))
            throw std::runtime_error("invalid saved character identity");
        poses.character_walkers.push_back({.id = w.id, .faction = w.faction, .player = w.player, .position = w.position, .linear_velocity = w.linear_velocity, .look = w.look, .group_sim_tick = w.group_sim, .group_sim_physics = w.group_sim});
    }
    std::vector<item_id> item_ids;
    for (const auto& v : saved.vessels)
        if (!valid_vessel_contents(v.layout, v.inventories, saved.next_item, item_ids))
            throw std::runtime_error("invalid saved vessel storage");
    for (const auto& v : saved.vessels)
        if ((std::ranges::adjacent_find(v.crafting_machines, std::ranges::greater_equal{}, &crafting_machine_state::part) != v.crafting_machines.end()) || !std::ranges::all_of(v.crafting_machines, [&](const auto& machine) { return valid_crafting_machine(v.layout, machine); }))
            throw std::runtime_error("invalid saved crafting machine");
    for (const auto& v : saved.vessels)
        if ((std::ranges::adjacent_find(v.excavators, std::ranges::greater_equal{}, &excavator_state::part) != v.excavators.end()) || !std::ranges::all_of(v.excavators, [&](const auto& state) {
                const auto part = std::ranges::find(v.layout.parts, state.part, &structure_part::id);
                return part != v.layout.parts.end() && find_module<excavator_module>(part_definition(part->kind)) && std::isfinite(state.work) && state.work >= 0 && state.deposit.kind == deposit_class::finite && deposit_at(m_terrain_world.seed(), state.deposit);
            }))
            throw std::runtime_error("invalid saved excavator");
    for (const auto& w : saved.character_walkers)
        if (!w.inventories.empty() && !valid_inventories(inventory_definitions_of(container_kind::character_walker), w.inventories, saved.next_item, item_ids))
            throw std::runtime_error("invalid saved character inventory");
    std::ranges::sort(item_ids);
    if (std::ranges::adjacent_find(item_ids) != item_ids.end())
        throw std::runtime_error("duplicate saved item");
    std::ranges::sort(poses.vessels, {}, &vessel_state::id);
    std::ranges::sort(poses.character_walkers, {}, &character_walker_state::id);
    if (std::ranges::adjacent_find(poses.character_walkers, {}, &character_walker_state::id) != poses.character_walkers.end())
        throw std::runtime_error("duplicate saved character");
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
    std::map<tree_id, snapped_tree> trees;
    uint64_t                        tree_revision = 0;
    for (const auto& t : saved.trees) {
        const auto found = find_tree(t.id);
        if (!found || t.snapped > tree_snap_count(*found) || !trees.emplace(t.id, snapped_tree{t.snapped, t.revision, t.wz_felled}).second)
            throw std::runtime_error("invalid saved tree");
        tree_revision = std::max(tree_revision, t.revision);
    }

    m_tick_game_head = saved.tick;
    m_next_group_sim = saved.next_group_sim;
    for (const auto& group : groups) {
        const auto wz_used = [&](const auto& actors) { return std::ranges::contains(actors, group.id, [](const auto& actor) { return actor.group_sim; }); };
        if (!wz_used(saved.vessels) && !wz_used(saved.character_walkers))
            continue;
        auto& tick_group = m_v_group_sim_tick.emplace_back(group_sim_tick{.id = group.id, .tick = saved.tick});
        auto& physics    = request_world(tick_group.v_group_sim_physics.emplace_back(group_sim_physics{.id = group.id}));
        if (!physics.rebase_world_origin(group.origin))
            throw std::runtime_error("invalid saved physics origin");
    }
    for (const auto& v : saved.vessels) {
        auto&            target = *find_group_sim(v.group_sim);
        simulated_vessel vessel{.faction = v.faction, .layout = std::make_shared<structure_layout>(v.layout), .commands = v.commands, .gas_temperature = v.gas_temperature, .shafts = v.shafts, .crafting_machines = v.crafting_machines, .excavators = v.excavators};
        if (!v.inventories.empty()) {
            vessel.inventories        = std::make_shared<const vessel_contents_list>(v.inventories);
            vessel.inventory_revision = 1;
        }
        for (const auto& hinge : v.hinges)
            vessel.hinge_targets[hinge.part] = hinge.target;
        build_vessel_bodies(*target.world, vessel, {v.position, v.rotation, v.linear_velocity, v.angular_velocity}, v.bodies);
        target.vessels.emplace(v.id, std::move(vessel));
    }
    for (const auto& w : saved.character_walkers) {
        auto&      target = *find_group_sim(w.group_sim);
        const auto mass   = actor_definition_of(container_kind::character_walker).mass + static_cast<float>(inventories_mass(w.inventories));
        const auto body   = target.world->create_rigid_body_world(character_walker_shape(), mass, w.position, {1, 0, 0, 0}, w.linear_velocity, true, 0.0f);
        if (!body)
            throw std::runtime_error("could not restore character body");
        target.character_walkers.emplace(w.id, simulated_character_walker{.faction = w.faction, .player = w.player, .body = body, .look = glm::normalize(w.look), .inventories = w.inventories.empty() ? empty_inventories(container_kind::character_walker) : std::make_shared<const std::vector<inventory_instance>>(w.inventories), .extract = w.extract, .held_main_hand = w.held_main_hand, .held_off_hand = w.held_off_hand, .action_states = w.action_states, .action_behaviours = character_action_behaviours(w.action_states)});
    }
    // Seats are restored once every vessel exists; one that no longer resolves is dropped.
    for (const auto& w : saved.character_walkers) {
        auto& target = *find_group_sim(w.group_sim);
        auto& walker = target.character_walkers.at(w.id);
        if (w.seat_vessel && seat_world_position(target, w.seat_vessel, static_cast<structure_part_id>(w.seat_part), w.seat_index) &&
            std::ranges::none_of(target.character_walkers, [&](const auto& other) { return other.second.seat_vessel == w.seat_vessel && other.second.seat_part == w.seat_part && other.second.seat_index == w.seat_index; })) {
            walker.seat_vessel = w.seat_vessel;
            walker.seat_part   = static_cast<structure_part_id>(w.seat_part);
            walker.seat_index  = w.seat_index;
        }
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
    m_trees            = std::move(trees);
    m_tree_revision    = tree_revision;
    publish_felled_trees();
    if (!next_edit_id)
        next_edit_id = edits.empty() ? 1 : edits.back().id + 1;
    m_regions = m_terrain_world.restore(edits, std::move(volumes), next_edit_id);
    for (auto& region : m_regions)
        region.tick = saved.tick;
    m_next_vessel           = saved.next_vessel;
    m_next_player           = saved.next_player;
    m_next_character_walker = saved.next_character_walker;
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
    if (!valid_vessel_snapshot(value) || std::ranges::any_of(value.vessels, [](const auto& v) { return !v.layout || v.layout->revision != v.layout_revision; }))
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
