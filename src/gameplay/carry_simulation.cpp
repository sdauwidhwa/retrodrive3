#include "gameplay/game_state.hpp"
#include "perf/zone_marker.hpp"

namespace {
struct influence {
    glm::dvec3 origin{};
    glm::quat  rotation{1, 0, 0, 0};
    glm::vec3  lo{}, hi{};
    float      volume{};
};

auto influence_of(const physics_world& world, handle_rigid_body body, const structure_rigid_group& group) -> influence {
    const auto pose    = world.get_world_transform(body);
    auto [lo, hi]      = structure_bounds(group);
    lo                -= k_influence_margin;
    hi                += k_influence_margin;
    const auto extent  = hi - lo;
    return {pose.position, pose.rotation, lo, hi, extent.x * extent.y * extent.z};
}

auto contains(const influence& value, const glm::dvec3& point, float margin) -> bool {
    const auto local = glm::conjugate(value.rotation) * glm::vec3{point - value.origin};
    return glm::all(glm::greaterThanEqual(local, value.lo - margin)) && glm::all(glm::lessThanEqual(local, value.hi + margin));
}

constexpr float k_support_margin = 0.05f;

struct carrier_acceleration {
    glm::vec3 linear{}, angular{};
    bool      done{};
};

struct body_state {
    glm::dvec3 position{};
    glm::quat  rotation{1, 0, 0, 0};
    glm::dvec3 center_of_mass{}, linear_velocity{};
    glm::vec3  angular_velocity{};
};

auto state_of(const physics_world& world, handle_rigid_body body) -> body_state {
    const auto pose   = world.get_world_transform(body);
    const auto motion = world.motion(body);
    return {pose.position, pose.rotation, motion.center_of_mass, motion.linear_velocity, motion.angular_velocity};
}

// A carrier's pose and motion, for moving body states into and out of its body coordinates.
struct carrier_pose {
    glm::dvec3                       position{};
    glm::quat                        rotation{1, 0, 0, 0};
    physics_world::rigid_body_motion motion;

    auto velocity_at(const glm::dvec3& point) const -> glm::dvec3 {
        return motion.linear_velocity + glm::dvec3{glm::cross(motion.angular_velocity, glm::vec3{point - motion.center_of_mass})};
    }
    auto into(const body_state& value) const -> body_state {
        const auto inverse = glm::conjugate(rotation);
        return {glm::dvec3{inverse * glm::vec3{value.position - position}}, glm::normalize(inverse * value.rotation), glm::dvec3{inverse * glm::vec3{value.center_of_mass - position}}, glm::dvec3{inverse * glm::vec3{value.linear_velocity - velocity_at(value.center_of_mass)}}, inverse * (value.angular_velocity - motion.angular_velocity)};
    }
    auto out_of(const body_state& value) const -> body_state {
        const auto center = position + glm::dvec3{rotation * glm::vec3{value.center_of_mass}};
        return {position + glm::dvec3{rotation * glm::vec3{value.position}}, glm::normalize(rotation * value.rotation), center, velocity_at(center) + glm::dvec3{rotation * glm::vec3{value.linear_velocity}}, motion.angular_velocity + rotation * value.angular_velocity};
    }
};

auto pose_of(const physics_world& world, handle_rigid_body body) -> carrier_pose {
    const auto pose = world.get_world_transform(body);
    return {pose.position, pose.rotation, world.motion(body)};
}
}

auto game_state::wz_manned(const group_sim_physics& physics, vessel_id vessel, structure_part_id part) const -> bool {
    return std::ranges::any_of(physics.character_walkers, [&](const auto& item) { return item.second.station_vessel == vessel && item.second.station_part == part; });
}

auto game_state::tick_game_physics(group_sim_tick& tick_group, group_sim_physics& physics) -> void {
    perf_zone_cpu zone("tick_game_physics");
    if (!physics.world)
        return;
    const auto tick = tick_group.tick + 1;
    update_terrain_colliders(physics, tick);
    follow_physics_origin(physics);
    for (auto& [id, vessel] : physics.vessels) {
        {
            std::scoped_lock lock(m_command_mutex);
            if (!m_players.contains(vessel.owner))
                vessel.throttle = 0;
        }
        vessel.known_force = vessel.known_torque = {};
        if (tick < vessel.control_until && vessel.throttle > 0) {
            std::optional<double> air;
            for (const auto& part : vessel.group->parts) {
                const auto* p_thruster = find_module<thruster_module>(part_definition(part.kind));
                if (!p_thruster || p_thruster->force == glm::vec3{} || (p_thruster->wz_operated && !wz_manned(physics, id, part.id)))
                    continue;
                float scale = vessel.throttle;
                if (p_thruster->wz_air_breathing) {
                    if (!air)
                        air = terrain_system::environment_at(m_terrain_world.seed(), physics.world->get_world_transform(vessel.body).position).air_density;
                    scale *= static_cast<float>(*air / terrain_system::k_sea_level_air_density);
                }
                const auto [force, torque]  = physics.world->local_force_and_torque(vessel.body, part.rotation * p_thruster->force * scale, part.position + part.rotation * p_thruster->application_point);
                vessel.known_force         += force;
                vessel.known_torque        += torque;
            }
            physics.world->add_force_and_torque(vessel.body, vessel.known_force, vessel.known_torque);
        }
    }
    update_carriers(physics);
    apply_terrain_gravity(physics);
    if (carry == carry_model::interior_copies)
        update_interiors(physics);
    control_character_walkers(physics, tick);
    if (carry != carry_model::interior_copies)
        apply_carry(physics);
    physics.world->step(engine.tick_seconds());
    if (carry == carry_model::interior_copies)
        settle_interiors(physics);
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
    for (const auto& [id, vessel] : physics.vessels)
        add(vessel.body);
    for (const auto& [id, walker] : physics.character_walkers)
        add(walker.body);
    for (const auto& [id, crate] : physics.cargo_crates)
        add(crate.body);
    if (mass_sum <= 0)
        return;
    const auto velocity = physics.terrain_colliders.empty() ? momentum / mass_sum : glm::dvec3{};
    if (glm::length(velocity - world.origin_velocity()) > k_origin_velocity_slack)
        world.set_origin_velocity(velocity);
    const auto offset = moment / mass_sum;
    if (glm::length(offset) > k_origin_position_slack)
        world.rebase_world_origin(world.world_origin() + offset);
}

// Membership uses last tick's carriers, so the result does not depend on processing order. A
// vessel can only be carried by a vessel with a larger influence, which rules out cycles.
auto game_state::update_carriers(group_sim_physics& physics) -> void {
    auto&                          world = *physics.world;
    std::map<vessel_id, influence> influences;
    for (const auto& [id, vessel] : physics.vessels)
        influences[id] = influence_of(world, vessel.body, *vessel.group);
    const auto nested_in = [&](vessel_id start, vessel_id target) {
        for (size_t depth = 0; start && depth <= physics.vessels.size(); ++depth) {
            if (start == target)
                return true;
            const auto found = physics.vessels.find(start);
            start            = found == physics.vessels.end() ? 0 : found->second.carrier;
        }
        return false;
    };
    const auto choose = [&](vessel_id current, const glm::dvec3& point, vessel_id self, float self_volume) -> vessel_id {
        const auto eligible = [&](vessel_id id) { return id != self && influences.at(id).volume > self_volume; };
        const bool keep     = current && influences.contains(current) && eligible(current) && contains(influences.at(current), point, k_influence_exit_margin);
        vessel_id  best{};
        float      best_volume = std::numeric_limits<float>::max();
        for (const auto& [id, value] : influences) {
            if (!eligible(id) || !contains(value, point, 0))
                continue;
            if (keep && (id == current || !nested_in(physics.vessels.at(id).carrier, current)))
                continue;
            if (value.volume < best_volume) {
                best        = id;
                best_volume = value.volume;
            }
        }
        return best ? best : keep ? current
                                  : 0;
    };
    std::map<vessel_id, vessel_id> vessel_carriers;
    for (const auto& [id, vessel] : physics.vessels)
        vessel_carriers[id] = choose(vessel.carrier, world.motion(vessel.body).center_of_mass, id, influences.at(id).volume);
    std::map<character_walker_id, vessel_id> walker_carriers;
    for (const auto& [id, walker] : physics.character_walkers)
        walker_carriers[id] = choose(walker.carrier, world.get_world_transform(walker.body).position, 0, 0);
    constexpr float                     crate_volume = 8 * k_cargo_crate_half_extent * k_cargo_crate_half_extent * k_cargo_crate_half_extent;
    std::map<cargo_crate_id, vessel_id> crate_carriers;
    for (const auto& [id, crate] : physics.cargo_crates)
        crate_carriers[id] = choose(crate.carrier, world.motion(crate.body).center_of_mass, 0, crate_volume);
    // Leaving every influence pays what local gravity gave the actor to the vessel it leaves, so
    // momentum is kept by actors that pass through without landing.
    const auto release = [&](vessel_id old, vessel_id carrier, handle_rigid_body body, float& debt) {
        if (carrier)
            return;
        if (debt > 0 && physics.vessels.contains(old)) {
            const auto vessel = physics.vessels.at(old).body;
            const auto force  = world.get_world_transform(vessel).rotation * glm::vec3{0, debt / engine.tick_seconds(), 0};
            world.add_force_and_torque(vessel, force, glm::cross(glm::vec3{world.motion(body).center_of_mass - world.motion(vessel).center_of_mass}, force));
        }
        debt = 0;
    };
    for (auto& [id, vessel] : physics.vessels) {
        release(vessel.carrier, vessel_carriers.at(id), vessel.body, vessel.support_debt);
        vessel.carrier = vessel_carriers.at(id);
    }
    for (auto& [id, crate] : physics.cargo_crates) {
        release(crate.carrier, crate_carriers.at(id), crate.body, crate.support_debt);
        crate.carrier = crate_carriers.at(id);
    }
    for (auto& [id, walker] : physics.character_walkers) {
        const auto carrier = walker_carriers.at(id);
        release(walker.carrier, carrier, walker.body, walker.support_debt);
        if (carrier == walker.carrier)
            continue;
        // Re-express the look in the new frame, so the world view does not move.
        const auto look = character_walker_reference(physics, walker) * walker.look;
        walker.carrier  = carrier;
        walker.look     = glm::normalize(glm::conjugate(character_walker_reference(physics, walker)) * look);
        ++walker.reference_epoch;
    }
}

// The smallest influence holding the point, as a new actor's first carrier.
auto game_state::carrier_at(const group_sim_physics& physics, const glm::dvec3& point) const -> vessel_id {
    vessel_id best{};
    float     best_volume = std::numeric_limits<float>::max();
    for (const auto& [id, vessel] : physics.vessels)
        if (const auto value = influence_of(*physics.world, vessel.body, *vessel.group); contains(value, point, 0) && value.volume < best_volume) {
            best        = id;
            best_volume = value.volume;
        }
    return best;
}

// Terrain gravity reaches uncarried bodies directly; sleeping ones keep resting. A vessel passes its
// share to the actors it carries, except while it rests on terrain: the ground holds it then, and
// its actors feel only its local gravity, as they do in its own world with interior copies.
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
        if (vessel.carrier)
            continue;
        const auto gravity = pull(vessel.body);
        if (physics.terrain_colliders.empty() || !world.wz_touching_static(vessel.body, k_support_margin))
            vessel.terrain_gravity = gravity;
    }
    for (auto& [id, walker] : physics.character_walkers)
        if (!walker.carrier)
            pull(walker.body);
    for (auto& [id, crate] : physics.cargo_crates)
        if (!crate.carrier)
            pull(crate.body);
}

// Carried actors follow their carrier's controlled motion: its thrust and terrain gravity (not
// contacts), rotation and the carrier's own carry, plus local gravity. See docs/simulation.md.
auto game_state::apply_carry(group_sim_physics& physics) -> void {
    auto&                                                 world = *physics.world;
    std::map<vessel_id, physics_world::rigid_body_motion> motions;
    std::map<vessel_id, glm::quat>                        rotations;
    std::map<vessel_id, carrier_acceleration>             accelerations;
    for (const auto& [id, vessel] : physics.vessels) {
        motions[id]   = world.motion(vessel.body);
        rotations[id] = world.get_world_transform(vessel.body).rotation;
    }
    // What each carried actor rests on, from bodies within 5 cm of it or a walker's ground: its
    // carrier or one of the carrier's carriers, a free vessel, or an actor that rests on something
    // itself (a crate stack, a shuttle parked in a hangar). Touching only floating things is not rest.
    struct carried_body {
        handle_rigid_body              body;
        vessel_id                      carrier;
        float*                         p_debt;
        std::vector<handle_rigid_body> nearby{};
        handle_rigid_body              support{};
    };
    std::vector<carried_body> carried;
    for (auto& [id, vessel] : physics.vessels)
        if (vessel.carrier)
            carried.push_back({vessel.body, vessel.carrier, &vessel.support_debt, world.touching(vessel.body, k_support_margin)});
    for (auto& [id, crate] : physics.cargo_crates)
        if (crate.carrier)
            carried.push_back({crate.body, crate.carrier, &crate.support_debt, world.touching(crate.body, k_support_margin)});
    for (auto& [id, walker] : physics.character_walkers)
        if (walker.carrier) {
            carried.push_back({walker.body, walker.carrier, &walker.support_debt, world.touching(walker.body, k_support_margin)});
            if (walker.ground && std::ranges::find(carried.back().nearby, walker.ground) == carried.back().nearby.end())
                carried.back().nearby.push_back(walker.ground);
        }
    for (bool wz_changed = true; wz_changed;) {
        wz_changed = false;
        for (auto& item : carried) {
            if (item.support)
                continue;
            const auto touches = [&](handle_rigid_body other) { return std::ranges::find(item.nearby, other) != item.nearby.end(); };
            for (vessel_id link = item.carrier; link && !item.support; link = physics.vessels.at(link).carrier)
                if (touches(physics.vessels.at(link).body))
                    item.support = physics.vessels.at(link).body;
            for (const auto& [id, vessel] : physics.vessels)
                if (!item.support && !vessel.carrier && touches(vessel.body))
                    item.support = vessel.body;
            for (const auto& other : carried)
                if (!item.support && other.support && touches(other.body))
                    item.support = other.body;
            wz_changed = wz_changed || static_cast<bool>(item.support);
        }
    }

    // A carrier resting on something does not fall, so its own local gravity is left out of the frame
    // its actors share.
    const auto rests = [&](handle_rigid_body body) {
        const auto found = std::ranges::find(carried, body, &carried_body::body);
        return found != carried.end() && static_cast<bool>(found->support);
    };
    const auto accelerate = [&](this const auto& self, vessel_id carrier, const glm::dvec3& point, const glm::dvec3& velocity, bool wz_gravity) -> std::pair<glm::vec3, glm::vec3> {
        const auto& motion        = motions.at(carrier);
        auto&       carrier_frame = accelerations[carrier];
        if (!carrier_frame.done) {
            const auto& vessel    = physics.vessels.at(carrier);
            carrier_frame.linear  = vessel.known_force * motion.inverse_mass + vessel.terrain_gravity;
            carrier_frame.angular = motion.inverse_inertia * vessel.known_torque;
            if (vessel.carrier) {
                const auto [linear, angular]  = self(vessel.carrier, motion.center_of_mass, motion.linear_velocity, !rests(vessel.body));
                carrier_frame.linear         += linear;
                carrier_frame.angular        += angular;
            }
            carrier_frame.done = true;
        }
        const glm::vec3 r        = point - motion.center_of_mass;
        const glm::vec3 w        = motion.angular_velocity;
        const glm::vec3 relative = glm::vec3{velocity - motion.linear_velocity} - glm::cross(w, r);
        const glm::vec3 linear   = carrier_frame.linear + glm::cross(carrier_frame.angular, r) + glm::cross(w, glm::cross(w, r)) + 2.0f * glm::cross(w, relative) +
                                   (wz_gravity ? rotations.at(carrier) * glm::vec3{0, -k_local_gravity, 0} : glm::vec3{});
        return {linear, carrier_frame.angular};
    };
    // Local gravity's reaction goes to what the actor rests on, so its weight on the deck is
    // balanced there and an actor floating or jumping inside pushes on nothing until it lands. What
    // local gravity gives an actor in the air is owed and paid on landing, less any upward thrust,
    // so a jump nets nothing, an actor arriving from outside delivers only the momentum it brought,
    // and a vessel hovering on thrust owes nothing. Floating actors that touch pass the debt along.
    const auto react = [&](vessel_id carrier, const physics_world::rigid_body_motion& actor, handle_rigid_body body, glm::vec3 thrust) {
        if (actor.inverse_mass <= 0)
            return;
        const auto& item = *std::ranges::find(carried, body, &carried_body::body);
        const auto  up   = rotations.at(carrier) * glm::vec3{0, 1, 0};
        if (carry == carry_model::resting_reaction) {
            if (item.support) {
                const auto force = up * (k_local_gravity / actor.inverse_mass);
                world.add_force_and_torque(item.support, force, glm::cross(glm::vec3{actor.center_of_mass - world.motion(item.support).center_of_mass}, force));
            }
            return;
        }
        float& debt = *item.p_debt;
        debt        = std::max(0.0f, debt + (k_local_gravity / actor.inverse_mass - glm::dot(thrust, up)) * engine.tick_seconds());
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
    for (auto& [id, vessel] : physics.vessels) {
        if (!vessel.carrier)
            continue;
        const auto& motion           = motions.at(id);
        const auto [linear, angular] = accelerate(vessel.carrier, motion.center_of_mass, motion.linear_velocity, true);
        world.add_velocity(vessel.body, linear * engine.tick_seconds(), angular * engine.tick_seconds());
        react(vessel.carrier, motion, vessel.body, vessel.known_force);
    }
    for (auto& [id, crate] : physics.cargo_crates) {
        if (!crate.carrier)
            continue;
        const auto motion            = world.motion(crate.body);
        const auto [linear, angular] = accelerate(crate.carrier, motion.center_of_mass, motion.linear_velocity, true);
        world.add_velocity(crate.body, linear * engine.tick_seconds(), angular * engine.tick_seconds());
        react(crate.carrier, motion, crate.body, {});
    }
    for (auto& [id, walker] : physics.character_walkers) {
        if (!walker.carrier)
            continue;
        const auto motion = world.motion(walker.body);
        world.add_velocity(walker.body, accelerate(walker.carrier, motion.center_of_mass, motion.linear_velocity, true).first * engine.tick_seconds(), {});
        react(walker.carrier, motion, walker.body, walker.thrust);
    }
}

namespace {
// A pair collides only in the interior of the innermost vessel enclosing both, or in the outer
// world when none does. A hull is its vessel.
class interior_pair_filter final : public JPH::GroupFilter {
public:
    explicit interior_pair_filter(vessel_id owner)
        : m_owner(owner) {}
    const std::map<uint64_t, std::vector<vessel_id>>* p_enclosures{};

    auto CanCollide(const JPH::CollisionGroup& first, const JPH::CollisionGroup& second) const -> bool override {
        const auto a = p_enclosures->find(key(first)), b = p_enclosures->find(key(second));
        if (a == p_enclosures->end() || b == p_enclosures->end())
            return !m_owner;
        for (const auto id : a->second)
            if (std::ranges::contains(b->second, id))
                return id == m_owner;
        return !m_owner;
    }
    static auto key(const JPH::CollisionGroup& group) -> uint64_t { return uint64_t{group.GetSubGroupID()} << 62 | group.GetGroupID(); }

private:
    vessel_id m_owner;
};

auto join(physics_world& world, handle_rigid_body body, const JPH::Ref<JPH::GroupFilter>& filter, uint64_t key) -> void {
    world.set_collision_group(body, filter.GetPtr(), static_cast<uint32_t>(key), static_cast<uint32_t>(key >> 62));
}

struct interior_actor {
    uint64_t          key{};
    handle_rigid_body body;
    vessel_id         carrier{};
};
}

auto game_state::actor_bodies(group_sim_physics& physics, uint64_t key, handle_rigid_body body) -> std::vector<actor_body> {
    std::vector<actor_body> out;
    if (const auto found = physics.enclosures.find(key); found != physics.enclosures.end())
        for (const auto id : found->second) {
            const auto interior = physics.interiors.find(id);
            if (interior == physics.interiors.end())
                continue;
            if (const auto copy = interior->second.copies.find(key); copy != interior->second.copies.end())
                out.push_back({interior->second.world.get(), copy->second, physics.world->get_world_transform(physics.vessels.at(id).body).rotation, id});
        }
    out.push_back({physics.world.get(), body});
    return out;
}

// Brings each interior in line with this tick's carriers: copies appear from the actor's state,
// follow its shape and mass, and go when it leaves. Carried vessels' thrust reaches their copies,
// and outer bodies receive local gravity in case they win.
auto game_state::update_interiors(group_sim_physics& physics) -> void {
    auto&                       world = *physics.world;
    std::vector<interior_actor> actors;
    for (const auto& [id, vessel] : physics.vessels)
        actors.push_back({id, vessel.body, vessel.carrier});
    for (const auto& [id, walker] : physics.character_walkers)
        actors.push_back({k_walker_key + id, walker.body, walker.carrier});
    for (const auto& [id, crate] : physics.cargo_crates)
        actors.push_back({k_crate_key + id, crate.body, crate.carrier});
    physics.enclosures.clear();
    for (const auto& actor : actors) {
        auto& chain = physics.enclosures[actor.key];
        if (physics.vessels.contains(actor.key))
            chain.push_back(actor.key);
        for (auto carrier = actor.carrier; carrier && chain.size() <= physics.vessels.size(); carrier = physics.vessels.at(carrier).carrier)
            chain.push_back(carrier);
    }
    if (!physics.outer_filter)
        physics.outer_filter = new interior_pair_filter(0);
    static_cast<interior_pair_filter&>(*physics.outer_filter).p_enclosures = &physics.enclosures;
    for (const auto& actor : actors)
        join(world, actor.body, physics.outer_filter, actor.key);

    const auto carried_by = [&](const interior_actor& actor, vessel_id id) {
        return actor.key != id && std::ranges::contains(physics.enclosures.at(actor.key), id);
    };
    std::erase_if(physics.interiors, [&](const auto& item) { return std::ranges::none_of(actors, [&](const interior_actor& actor) { return carried_by(actor, item.first); }); });
    for (auto& [id, interior] : physics.interiors)
        std::erase_if(interior.copies, [&](const auto& copy) {
            const bool wz_kept = std::ranges::any_of(actors, [&](const interior_actor& actor) { return actor.key == copy.first && carried_by(actor, id); });
            if (!wz_kept)
                interior.world->destroy(copy.second);
            return !wz_kept;
        });
    for (const auto& actor : actors)
        for (const auto id : physics.enclosures.at(actor.key)) {
            if (id == actor.key)
                continue;
            auto&      interior = physics.interiors[id];
            const auto carrier  = physics.vessels.at(id).body;
            const auto hull     = world.copy_of(carrier).shape;
            const auto source   = world.copy_of(actor.body);
            if (!interior.world) {
                interior.world  = std::make_unique<physics_world>();
                interior.filter = new interior_pair_filter(id);
                interior.world->initialize({}, true);
                interior.world->set_gravity({0, -k_local_gravity, 0});
            }
            static_cast<interior_pair_filter&>(*interior.filter).p_enclosures = &physics.enclosures;
            if (!interior.hull || interior.world->copy_of(interior.hull).shape != hull) {
                if (interior.hull)
                    interior.world->destroy(interior.hull);
                interior.hull = interior.world->create_rigid_body(hull.GetPtr(), 0, {}, {1, 0, 0, 0});
                join(*interior.world, interior.hull, interior.filter, id);
                for (const auto& [key, copy] : interior.copies)
                    interior.world->activate(copy);
            }
            if (const auto found = interior.copies.find(actor.key); found != interior.copies.end()) {
                const auto copy = interior.world->copy_of(found->second);
                if (copy.shape != source.shape)
                    interior.world->replace_dynamic_shape(found->second, source.shape.GetPtr());
                if (std::abs(copy.mass - source.mass) > 1e-4f * source.mass)
                    interior.world->set_mass(found->second, source.mass);
                join(*interior.world, found->second, interior.filter, actor.key);
                continue;
            }
            const auto state = pose_of(world, carrier).into(state_of(world, actor.body));
            const auto copy  = interior.world->create_rigid_body(source.shape.GetPtr(), source.mass, glm::vec3{state.position}, state.rotation, glm::vec3{state.linear_velocity}, source.wz_rotation_locked, source.friction);
            if (!copy)
                throw std::runtime_error("could not copy an actor into an interior");
            interior.world->set_angular_velocity(copy, state.angular_velocity);
            join(*interior.world, copy, interior.filter, actor.key);
            interior.copies.emplace(actor.key, copy);
        }
    for (const auto& actor : actors) {
        if (!actor.carrier)
            continue;
        const auto rotation = world.get_world_transform(physics.vessels.at(actor.carrier).body).rotation;
        world.add_velocity(actor.body, rotation * glm::vec3{0, -k_local_gravity * engine.tick_seconds(), 0}, {});
        if (const auto vessel = physics.vessels.find(actor.key); vessel != physics.vessels.end())
            for (const auto& item : actor_bodies(physics, actor.key, actor.body))
                if (item.p_world != &world)
                    item.p_world->add_force_and_torque(item.body, glm::conjugate(item.rotation) * vessel->second.known_force, glm::conjugate(item.rotation) * vessel->second.known_torque);
    }
}

// Steps every interior, then settles each carried actor, outermost carriers first: its innermost
// body touching something wins, its carrier's interior when none does, and the others follow.
auto game_state::settle_interiors(group_sim_physics& physics) -> void {
    auto& world = *physics.world;
    for (auto& [id, interior] : physics.interiors)
        interior.world->step(engine.tick_seconds());
    std::vector<std::pair<size_t, interior_actor>> ordered;
    for (const auto& [id, vessel] : physics.vessels)
        if (vessel.carrier)
            ordered.push_back({
                physics.enclosures.at(id).size(),
                {id, vessel.body, vessel.carrier}
            });
    for (const auto& [id, walker] : physics.character_walkers)
        if (walker.carrier)
            ordered.push_back({
                physics.enclosures.at(k_walker_key + id).size() + 1,
                {k_walker_key + id, walker.body, walker.carrier}
            });
    for (const auto& [id, crate] : physics.cargo_crates)
        if (crate.carrier)
            ordered.push_back({
                physics.enclosures.at(k_crate_key + id).size() + 1,
                {k_crate_key + id, crate.body, crate.carrier}
            });
    std::ranges::stable_sort(ordered, {}, &std::pair<size_t, interior_actor>::first);
    for (const auto& [levels, actor] : ordered) {
        const auto  bodies = actor_bodies(physics, actor.key, actor.body);
        const auto  winner = std::ranges::find_if(bodies, [](const actor_body& item) { return !item.p_world->touching(item.body, k_support_margin).empty(); });
        const auto& from   = winner == bodies.end() ? bodies.front() : *winner;
        const auto  state  = !from.owner ? state_of(world, actor.body) : pose_of(world, physics.vessels.at(from.owner).body).out_of(state_of(*from.p_world, from.body));
        for (const auto& item : bodies) {
            if (&item == &from)
                continue;
            const auto value = !item.owner ? state : pose_of(world, physics.vessels.at(item.owner).body).into(state);
            item.p_world->set_state(item.body, value.position, value.rotation, value.linear_velocity, value.angular_velocity);
        }
    }
}
