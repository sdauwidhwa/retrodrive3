#include "core/task_group.hpp"
#include "core/thread_pool.hpp"
#include "gameplay/game_state.hpp"
#include "perf/zone_marker.hpp"
#include <unordered_map>

namespace {
auto wz_linked(const glm::dvec3& a_position, const glm::dvec3& a_velocity, double a_radius, const glm::dvec3& b_position, const glm::dvec3& b_velocity, double b_radius, double margin, double horizon) -> bool {
    return glm::distance(a_position, b_position) - a_radius - b_radius < margin + 2 * glm::distance(a_velocity, b_velocity) * horizon;
}

// Roots are always the lowest index of their set, so results do not depend on union order.
struct union_find {
    std::vector<size_t> v_parent;
    explicit union_find(size_t count)
        : v_parent(count) {
        for (size_t i = 0; i < count; ++i)
            v_parent[i] = i;
    }
    auto find(size_t i) -> size_t {
        while (v_parent[i] != i)
            i = v_parent[i] = v_parent[v_parent[i]];
        return i;
    }
    auto unite(size_t a, size_t b) -> void {
        a = find(a);
        b = find(b);
        if (a != b)
            v_parent[std::max(a, b)] = std::min(a, b);
    }
};
}

auto game_state::find_character_walker(character_walker_id id) -> located_character_walker {
    for (auto& tick_group : m_v_group_sim_tick)
        for (auto& physics : tick_group.v_group_sim_physics)
            if (const auto found = physics.character_walkers.find(id); found != physics.character_walkers.end())
                return {&physics, &found->second};
    return {};
}

auto game_state::find_cargo_crate(cargo_crate_id id) -> located_cargo_crate {
    for (auto& tick_group : m_v_group_sim_tick)
        for (auto& physics : tick_group.v_group_sim_physics)
            if (const auto found = physics.cargo_crates.find(id); found != physics.cargo_crates.end())
                return {&physics, &found->second};
    return {};
}

auto game_state::character_walker_count() const -> size_t {
    size_t count{};
    for (const auto& tick_group : m_v_group_sim_tick)
        for (const auto& physics : tick_group.v_group_sim_physics)
            count += physics.character_walkers.size();
    return count;
}

auto game_state::cargo_crate_count() const -> size_t {
    size_t count{};
    for (const auto& tick_group : m_v_group_sim_tick)
        for (const auto& physics : tick_group.v_group_sim_physics)
            count += physics.cargo_crates.size();
    return count;
}

auto game_state::find_group_sim(group_sim_tick_id id) -> group_sim_physics* {
    const auto found = std::ranges::lower_bound(m_v_group_sim_tick, id, {}, &group_sim_tick::id);
    return found != m_v_group_sim_tick.end() && found->id == id ? &found->v_group_sim_physics.front() : nullptr;
}

auto game_state::create_group_sim(glm::dvec3 origin, glm::dvec3 origin_velocity) -> group_sim_physics& {
    if (!m_next_group_sim)
        throw std::overflow_error("simulation group identities exhausted");
    const auto id         = m_next_group_sim++;
    auto&      tick_group = m_v_group_sim_tick.emplace_back(group_sim_tick{.id = id, .tick = m_tick_game_head ? m_tick_game_head - 1 : 0});
    auto&      physics    = tick_group.v_group_sim_physics.emplace_back(group_sim_physics{.id = id});
    auto&      world      = request_world(physics);
    if (!world.rebase_world_origin(origin) || !world.set_origin_velocity(origin_velocity))
        throw std::runtime_error("invalid simulation group frame");
    return physics;
}

auto game_state::group_sim_members(const group_sim_physics& physics) const -> std::vector<group_sim_member> {
    std::vector<group_sim_member> members;
    if (!physics.world)
        return members;
    const auto& world = *physics.world;
    for (const auto& [id, vessel] : physics.vessels)
        members.push_back({
            .key        = id,
            .position   = world.get_world_transform(vessel.body).position,
            .velocity   = world.motion(vessel.body).linear_velocity,
            .radius     = structure_radius(*vessel.posed) + k_vessel_group_margin,
            .v_bound_to = {vessel.carrier.vessel, 0}
        });
    for (const auto& [id, walker] : physics.character_walkers)
        members.push_back({
            .key        = k_walker_key + id,
            .position   = world.get_world_transform(walker.body).position,
            .velocity   = world.motion(walker.body).linear_velocity,
            .radius     = k_character_walker_bounding_radius,
            .v_bound_to = {walker.carrier.vessel, walker.station_vessel}
        });
    for (const auto& [id, crate] : physics.cargo_crates)
        members.push_back({
            .key        = k_crate_key + id,
            .position   = world.get_world_transform(crate.body).position,
            .velocity   = world.motion(crate.body).linear_velocity,
            .radius     = k_cargo_crate_bounding_radius,
            .v_bound_to = {crate.carrier.vessel, 0}
        });
    return members;
}

auto game_state::move_to_group_sim(group_sim_tick_id from_id, group_sim_tick_id to_id, std::span<const uint64_t> keys) -> void {
    auto&      from     = *find_group_sim(from_id);
    auto&      to       = *find_group_sim(to_id);
    auto&      target   = request_world(to);
    const auto transfer = [&](handle_rigid_body& body) {
        body = from.world->transfer_rigid_body(body, target);
        if (!body)
            throw std::runtime_error("could not move a body between simulation groups");
    };
    for (const auto key : keys) {
        if (key >= k_crate_key) {
            auto node = from.cargo_crates.extract(key - k_crate_key);
            transfer(node.mapped().body);
            to.cargo_crates.insert(std::move(node));
        } else if (key >= k_walker_key) {
            auto node = from.character_walkers.extract(key - k_walker_key);
            transfer(node.mapped().body);
            to.character_walkers.insert(std::move(node));
        } else {
            auto  node   = from.vessels.extract(key);
            auto& vessel = node.mapped();
            // A building's static bodies need a frame at rest.
            if (std::ranges::contains(vessel.bodies.v_fixed, true) && !target.set_origin_velocity({}))
                throw std::runtime_error("could not stop a simulation group's frame for a building");
            unlink_vessel_bodies(*from.world, vessel);
            transfer(vessel.body);
            for (auto& body : vessel.v_other_bodies)
                transfer(body);
            link_vessel_bodies(target, vessel);
            to.vessels.insert(std::move(node));
        }
    }
}

auto game_state::erase_empty_groups_sim() -> void {
    std::erase_if(m_v_group_sim_tick, [](const group_sim_tick& tick_group) { return tick_group.v_group_sim_physics.front().wz_empty(); });
}

auto game_state::group_sim_for(glm::dvec3 position, double radius, glm::dvec3 velocity) -> group_sim_physics& {
    std::vector<group_sim_tick_id> v_near;
    for (const auto& tick_group : m_v_group_sim_tick)
        for (const auto& member : group_sim_members(tick_group.v_group_sim_physics.front()))
            if (wz_linked(position, velocity, radius, member.position, member.velocity, member.radius, engine.group_sim_merge_margin, engine.tick_seconds())) {
                v_near.push_back(tick_group.id);
                break;
            }
    if (v_near.empty())
        return create_group_sim(position, velocity);
    const auto survivor = *std::ranges::max_element(v_near, [&](group_sim_tick_id a, group_sim_tick_id b) {
        const auto count = [&](group_sim_tick_id id) { return group_sim_members(*find_group_sim(id)).size(); };
        return count(a) != count(b) ? count(a) < count(b) : a > b;
    });
    for (const auto id : v_near)
        if (id != survivor) {
            std::vector<uint64_t> keys;
            for (const auto& member : group_sim_members(*find_group_sim(id)))
                keys.push_back(member.key);
            move_to_group_sim(id, survivor, keys);
        }
    erase_empty_groups_sim();
    return *find_group_sim(survivor);
}

// Groups whose actors could touch during the next tick merge into the one with the most actors.
auto game_state::merge_groups_sim() -> void {
    perf_zone_cpu zone("group_sim:merge");
    erase_empty_groups_sim();
    if (m_v_group_sim_tick.size() < 2)
        return;
    struct group_view {
        group_sim_tick_id             id{};
        std::vector<group_sim_member> v_members;
        glm::dvec3                    lo{}, hi{};
        double                        speed{};
    };
    std::vector<group_view>              groups;
    std::unordered_map<uint64_t, size_t> group_of_key;
    for (const auto& tick_group : m_v_group_sim_tick) {
        auto& view = groups.emplace_back(group_view{.id = tick_group.id, .v_members = group_sim_members(tick_group.v_group_sim_physics.front()), .lo = glm::dvec3{std::numeric_limits<double>::max()}, .hi = glm::dvec3{std::numeric_limits<double>::lowest()}});
        for (const auto& member : view.v_members) {
            view.lo    = glm::min(view.lo, member.position - member.radius);
            view.hi    = glm::max(view.hi, member.position + member.radius);
            view.speed = std::max(view.speed, glm::length(member.velocity));
            group_of_key.emplace(member.key, groups.size() - 1);
        }
    }
    union_find sets(groups.size());
    for (size_t i = 0; i < groups.size(); ++i) {
        for (const auto& member : groups[i].v_members)
            for (const auto bound : member.v_bound_to)
                if (const auto found = group_of_key.find(bound); bound && found != group_of_key.end())
                    sets.unite(i, found->second);
        for (size_t j = i + 1; j < groups.size(); ++j) {
            const auto   gap   = glm::max(glm::dvec3{0}, glm::max(groups[i].lo - groups[j].hi, groups[j].lo - groups[i].hi));
            const double reach = engine.group_sim_merge_margin + 2 * (groups[i].speed + groups[j].speed) * engine.tick_seconds();
            if (glm::length(gap) >= reach || sets.find(i) == sets.find(j))
                continue;
            const bool wz_near = std::ranges::any_of(groups[i].v_members, [&](const group_sim_member& a) {
                return std::ranges::any_of(groups[j].v_members, [&](const group_sim_member& b) {
                    return wz_linked(a.position, a.velocity, a.radius, b.position, b.velocity, b.radius, engine.group_sim_merge_margin, engine.tick_seconds());
                });
            });
            if (wz_near)
                sets.unite(i, j);
        }
    }
    for (size_t root = 0; root < groups.size(); ++root) {
        if (sets.find(root) != root)
            continue;
        size_t survivor = root;
        for (size_t i = root + 1; i < groups.size(); ++i)
            if (sets.find(i) == root && groups[i].v_members.size() > groups[survivor].v_members.size())
                survivor = i;
        for (size_t i = root; i < groups.size(); ++i) {
            if (i == survivor || sets.find(i) != root)
                continue;
            std::vector<uint64_t> keys;
            for (const auto& member : groups[i].v_members)
                keys.push_back(member.key);
            move_to_group_sim(groups[i].id, groups[survivor].id, keys);
        }
    }
    erase_empty_groups_sim();
}

// Within each group, actors that could not touch for a whole grouping period form their own
// groups. The largest part keeps the group; each other part gets a new one, framed at its centre.
auto game_state::split_groups_sim() -> void {
    perf_zone_cpu                  zone("group_sim:split");
    std::vector<group_sim_tick_id> ids;
    for (const auto& tick_group : m_v_group_sim_tick)
        ids.push_back(tick_group.id);
    for (const auto id : ids) {
        const auto members = group_sim_members(*find_group_sim(id));
        if (members.size() < 2)
            continue;
        std::unordered_map<uint64_t, size_t> index_of_key;
        for (size_t i = 0; i < members.size(); ++i)
            index_of_key.emplace(members[i].key, i);
        union_find parts(members.size());
        for (size_t i = 0; i < members.size(); ++i) {
            for (const auto bound : members[i].v_bound_to)
                if (const auto found = index_of_key.find(bound); bound && found != index_of_key.end())
                    parts.unite(i, found->second);
            for (size_t j = i + 1; j < members.size(); ++j)
                if (wz_linked(members[i].position, members[i].velocity, members[i].radius, members[j].position, members[j].velocity, members[j].radius, engine.group_sim_split_margin, engine.tick_game_grouping * engine.tick_seconds()))
                    parts.unite(i, j);
        }
        std::map<size_t, std::vector<size_t>> by_root;
        for (size_t i = 0; i < members.size(); ++i)
            by_root[parts.find(i)].push_back(i);
        if (by_root.size() < 2)
            continue;
        // Roots are each part's lowest index, and members are ordered by key, so this order is stable.
        std::vector<std::vector<size_t>> ordered;
        for (auto& [root, indices] : by_root)
            ordered.push_back(std::move(indices));
        const auto largest = std::ranges::max_element(ordered, [](const auto& a, const auto& b) { return a.size() < b.size(); });
        for (auto it = ordered.begin(); it != ordered.end(); ++it) {
            if (it == largest)
                continue;
            glm::dvec3            center{}, velocity{};
            std::vector<uint64_t> keys;
            for (const auto i : *it) {
                center   += members[i].position;
                velocity += members[i].velocity;
                keys.push_back(members[i].key);
            }
            const auto count = static_cast<double>(it->size());
            const auto to    = create_group_sim(center / count, velocity / count).id;
            move_to_group_sim(id, to, keys);
        }
    }
}

auto game_state::step_groups_sim(thread_pool* p_workers) -> void {
    std::vector<group_sim_tick*> stepped;
    for (auto& tick_group : m_v_group_sim_tick)
        if (tick_group.v_group_sim_physics.front().world)
            stepped.push_back(&tick_group);
    const auto step = [this](group_sim_tick* p_tick_group) { tick_game_physics(*p_tick_group, p_tick_group->v_group_sim_physics.front()); };
    if (!p_workers || stepped.size() < 2) {
        for (auto* p_tick_group : stepped)
            step(p_tick_group);
        return;
    }
    task_group jobs;
    for (size_t i = 1; i < stepped.size(); ++i)
        jobs.submit(*p_workers, [step, p_tick_group = stepped[i]] { step(p_tick_group); }, p_workers->max_priority(), "group_sim:step");
    step(stepped.front());
    jobs.wait();
}
