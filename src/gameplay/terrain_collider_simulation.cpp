#include "gameplay/game_state.hpp"
#include "gameplay/terrain_surface.hpp"
#include "perf/zone_marker.hpp"
#include "utils/deterministic_math.hpp"
#include <set>

auto game_state::terrain_collider_shape(terrain_system::chunk_id id, uint64_t tick) -> const terrain_shape {
    const auto revision = m_terrain_world.chunk_source_revision(id);
    {
        std::scoped_lock lock(m_terrain_shape_mutex);
        if (const auto found = m_terrain_shapes.find(id); found != m_terrain_shapes.end() && found->second.revision == revision) {
            found->second.used = std::max(found->second.used, tick);
            return found->second;
        }
    }
    const auto       value = m_terrain_world.build_chunk(id);
    constexpr size_t side  = terrain_system::k_chunk_size_in_vertices;
    terrain_shape    built{.revision = value.m_source_revision, .content = 0xcbf29ce484222325ULL ^ static_cast<uint64_t>(value.m_content), .used = tick};
    if (value.m_content == terrain_system::chunk_content::surface) {
        for (const auto byte : std::as_bytes(std::span<const int16_t>{&value.m_surface->signed_distance.data[0][0][0], side * side * side}))
            built.content = (built.content ^ std::to_integer<uint64_t>(byte)) * 0x100000001b3ULL;
        std::vector<float> field(side * side * side);
        for (size_t z = 0; z < side; ++z)
            for (size_t y = 0; y < side; ++y)
                for (size_t x = 0; x < side; ++x)
                    field[(z * side + y) * side + x] = value.signed_distance_at(static_cast<int>(z), static_cast<int>(y), static_cast<int>(x), 0);
        const auto surface = terrain_system::polygonize_lattice(field, static_cast<float>(terrain_system::cell_size_in_meters(0)));
        built.shape        = physics_world::make_static_triangle_mesh_shape(surface.positions, surface.indices);
    }
    std::scoped_lock lock(m_terrain_shape_mutex);
    m_terrain_shapes[id] = built;
    return built;
}

auto game_state::evict_terrain_shapes(uint64_t tick) -> void {
    std::scoped_lock lock(m_terrain_shape_mutex);
    if (m_terrain_shapes.size() > k_terrain_shape_cache)
        std::erase_if(m_terrain_shapes, [&](const auto& item) { return item.second.used + engine.tick_game_per_second < tick; });
}

// Chunks are installed and removed in ID order, so the world comes out the same however groups are
// scheduled. Edits or a bake revisit every collider; otherwise only new ones are built.
auto game_state::update_terrain_colliders(group_sim_physics& physics, uint64_t tick) -> void {
    perf_zone_cpu                                   zone("update_terrain_colliders");
    auto&                                           world = *physics.world;
    const double                                    span  = terrain_system::chunk_span_in_meters(0);
    std::set<terrain_system::chunk_id, chunk_order> needed;
    const auto                                      members = group_sim_members(physics);
    update_monolith_colliders(physics, members);
    update_tree_colliders(physics, members, tick);
    for (const auto& member : members) {
        const double reach = member.radius + k_terrain_collider_margin + std::min(glm::length(member.velocity) * 2 * engine.tick_seconds(), k_terrain_collider_lookahead);
        if (!m_terrain_world.surface_may_be_near(member.position, reach))
            continue;
        const auto low = glm::floor((member.position - reach) / span), high = glm::floor((member.position + reach) / span);
        for (double z = low.z; z <= high.z; ++z)
            for (double y = low.y; y <= high.y; ++y)
                for (double x = low.x; x <= high.x; ++x) {
                    const glm::dvec3 origin{x * span, y * span, z * span};
                    if (glm::distance(glm::clamp(member.position, origin, origin + span), member.position) <= reach)
                        needed.insert({0, static_cast<int64_t>(z), static_cast<int64_t>(y), static_cast<int64_t>(x)});
                }
    }
    if (!needed.empty() && !physics.wz_static_colliders())
        world.set_origin_velocity({});
    for (const auto& id : needed)
        physics.terrain_colliders[id].needed_until = tick + engine.tick_game_per_second;
    const std::pair revisions{m_terrain_world.edit_revision(), m_terrain_world.volumes_revision()};
    const bool      wz_changed = std::exchange(physics.terrain_revisions, revisions) != revisions;
    for (auto it = physics.terrain_colliders.begin(); it != physics.terrain_colliders.end();) {
        auto& [id, collider] = *it;
        if (collider.needed_until <= tick) {
            if (collider.handle)
                world.destroy(collider.handle);
            it = physics.terrain_colliders.erase(it);
            continue;
        }
        if (!collider.wz_built || wz_changed) {
            const auto shape = terrain_collider_shape(id, tick);
            if (!collider.wz_built || shape.content != collider.content) {
                if (collider.handle)
                    world.destroy(collider.handle);
                collider.handle   = shape.shape ? world.create_static_collision(physics_world::prepare_static_collision(shape.shape, terrain_system::chunk_origin_in_meters(id))) : handle_static_collision{};
                collider.wz_built = true;
                collider.content  = shape.content;
            }
        }
        ++it;
    }
}

auto game_state::update_monolith_colliders(group_sim_physics& physics, std::span<const group_sim_member> members) -> void {
    auto&                world  = *physics.world;
    const double         radius = glm::length(glm::dvec3{k_faction_monolith_half_extent});
    std::set<faction_id> needed;
    for (const auto& monolith : faction_monoliths())
        for (const auto& member : members) {
            const double reach = member.radius + radius + k_terrain_collider_margin + std::min(glm::length(member.velocity) * 2 * engine.tick_seconds(), k_terrain_collider_lookahead);
            if (glm::distance(member.position, monolith.center) <= reach) {
                needed.insert(monolith.faction);
                break;
            }
        }
    if (!needed.empty() && !physics.wz_static_colliders())
        world.set_origin_velocity({});
    std::erase_if(physics.monolith_colliders, [&](auto& item) {
        if (needed.contains(item.first))
            return false;
        if (item.second)
            world.destroy(item.second);
        return true;
    });
    for (const auto& monolith : faction_monoliths())
        if (needed.contains(monolith.faction) && !physics.monolith_colliders.contains(monolith.faction))
            physics.monolith_colliders[monolith.faction] = world.create_static_collision(physics_world::prepare_static_box_collision(k_faction_monolith_half_extent, monolith.center, monolith.rotation));
}

auto game_state::trees_in_cell(tree_cell_id cell) const -> std::shared_ptr<const std::vector<tree>> {
    return m_tree_cells.get_or_generate(cell, [&] { return ::trees_in_cell(m_terrain_world.seed(), cell); });
}

// A trunk rises along gravity's up from a base at most its height below, so the cells searched run
// that far down from each actor. A cell not yet placed is placed within the tick.
auto game_state::update_tree_colliders(group_sim_physics& physics, std::span<const group_sim_member> members, uint64_t tick) -> void {
    perf_zone_cpu           zone("update_tree_colliders");
    auto&                   world = *physics.world;
    std::map<tree_id, tree> needed;
    const auto              felled = felled_trees();
    for (const auto& member : members) {
        const double reach = member.radius + k_terrain_collider_margin + std::min(glm::length(member.velocity) * 2 * engine.tick_seconds(), k_terrain_collider_lookahead);
        if (!m_terrain_world.surface_may_be_near(member.position, reach + k_tree_height_limit))
            continue;
        const auto gravity = terrain_system::environment_at(m_terrain_world.seed(), member.position).gravity;
        if (glm::length(gravity) <= 0)
            continue;
        const glm::dvec3 lowest = member.position + glm::normalize(gravity) * k_tree_height_limit;
        const double     grow   = reach + k_tree_trunk_limit;
        const auto       low    = tree_cell_of(glm::min(member.position, lowest) - grow);
        const auto       high   = tree_cell_of(glm::max(member.position, lowest) + grow);
        for (int64_t z = low.z; z <= high.z; ++z)
            for (int64_t y = low.y; y <= high.y; ++y)
                for (int64_t x = low.x; x <= high.x; ++x)
                    for (const auto& value : *trees_in_cell({x, y, z})) {
                        if (felled->contains(value.id))
                            continue;
                        const glm::dvec3 axis   = glm::dvec3{value.up} * static_cast<double>(value.height);
                        const double     along  = std::clamp(glm::dot(member.position - value.base, axis) / glm::dot(axis, axis), 0.0, 1.0);
                        const double     offset = glm::distance(member.position, value.base + axis * along);
                        if (offset <= reach + value.trunk_radius)
                            needed.emplace(value.id, value);
                    }
    }
    if (!needed.empty() && !physics.wz_static_colliders())
        world.set_origin_velocity({});
    for (const auto& [id, value] : needed)
        physics.tree_colliders[id].needed_until = tick + engine.tick_game_per_second;
    for (auto it = physics.tree_colliders.begin(); it != physics.tree_colliders.end();) {
        auto& [id, collider] = *it;
        if (collider.needed_until <= tick) {
            if (collider.handle)
                world.destroy(collider.handle);
            it = physics.tree_colliders.erase(it);
            continue;
        }
        if (!collider.wz_built) {
            const auto& value  = needed.at(id);
            const auto  up     = glm::normalize(value.up);
            const auto  turn   = glm::cross(glm::vec3{0, 1, 0}, up);
            const auto  upward = up.y < -0.9999f ? deterministic_math::angle_axis(glm::pi<float>(), glm::vec3{1, 0, 0}) : glm::normalize(glm::quat{1 + up.y, turn.x, turn.y, turn.z});
            const auto  center = value.base + glm::dvec3{value.up} * (0.5 * value.height);
            collider.handle    = world.create_static_collision(physics_world::prepare_static_cylinder_collision(value.trunk_radius, 0.5f * value.height, center, upward));
            collider.wz_built  = true;
        }
        ++it;
    }
}
