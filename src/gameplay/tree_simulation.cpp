#include "gameplay/game_content.hpp"
#include "gameplay/game_state.hpp"
#include "utils/deterministic_math.hpp"

namespace {
constexpr double k_root_search = 3.0;  // Metres up the axis to look for the ground.
constexpr float  k_topple_spin = 0.3f; // Radians per second a tree cut through starts falling with.

auto clamped_parameters(part_kind kind, std::initializer_list<float> values) -> std::vector<float> {
    const auto         ranges = part_parameters(kind);
    std::vector<float> out;
    for (size_t i = 0; i < ranges.size(); ++i)
        out.push_back(std::clamp(values.begin()[i], ranges[i].minimum, ranges[i].maximum));
    return out;
}
}

auto game_state::tree_felled(tree_id id) const -> bool {
    std::scoped_lock lock(m_command_mutex);
    const auto       found = m_trees.find(id);
    return found != m_trees.end() && found->second.wz_felled;
}

auto game_state::felled_trees() const -> std::shared_ptr<const std::set<tree_id>> {
    std::scoped_lock lock(m_command_mutex);
    return m_felled_trees;
}

auto game_state::publish_felled_trees() -> void {
    auto felled = std::make_shared<std::set<tree_id>>();
    for (const auto& [id, state] : m_trees)
        if (state.wz_felled)
            felled->insert(id);
    if (*felled != *m_felled_trees)
        m_felled_trees = std::move(felled);
}

// The root runs from the sunk base up to the ground along the axis, the trunk from there to the
// crown's base and the crown to the top; parts welded in one body must not overlap.
auto game_state::fell_tree(group_sim_physics& physics, faction_id faction, const tree& value) -> std::optional<chopped_part> {
    if (vessel_count() >= engine.vessels)
        return std::nullopt;
    if (!m_next_vessel)
        throw std::overflow_error("vessel identities exhausted");
    const auto&      species = tree_species_of(value.species);
    const auto       up      = glm::normalize(value.up);
    const glm::dvec3 axis{up};
    double           ground = 0.05;
    while (ground < k_root_search && m_terrain_world.sample_signed_distance(value.base + axis * ground) < 0)
        ground += 0.05;
    const auto       root_kind = species.root_part.index, trunk_kind = species.trunk_part.index, crown_kind = species.crown_part.index;
    const float      crown_at   = static_cast<float>(species.canopy_base) * value.height;
    const auto       root_size  = clamped_parameters(root_kind, {static_cast<float>(ground), value.trunk_radius});
    const auto       trunk_size = clamped_parameters(trunk_kind, {crown_at - root_size[0], value.trunk_radius});
    const float      crown_base = root_size[0] + trunk_size[0];
    structure_layout layout{
        .revision = 3,
        .parts    = {
                     {.id = 1, .kind = root_kind, .parameters = root_size},
                     {.id = 2, .kind = trunk_kind, .position = {0, root_size[0], 0}, .parameters = trunk_size},
                     {.id = 3, .kind = crown_kind, .position = {0, crown_base, 0}, .parameters = clamped_parameters(crown_kind, {value.height - crown_base, tree_canopy_radius(value)})},
                     },
        .welds = {{.ends = {{{2, 0}, {1, 0}}}},                                                     {.ends = {{{3, 0}, {2, 0}}}}                                                                                                              },
    };
    const auto                           turn     = glm::cross(glm::vec3{0, 1, 0}, up);
    const auto                           rotation = up.y < -0.9999f ? deterministic_math::angle_axis(glm::pi<float>(), glm::vec3{1, 0, 0}) : glm::normalize(glm::quat{1 + up.y, turn.x, turn.y, turn.z});
    const auto                           position = value.base + glm::dvec3{rotation * recenter_structure(layout)};
    simulated_vessel                     vessel{.faction = faction, .layout = std::make_shared<structure_layout>(std::move(layout)), .carrier = carrier_at(physics, position)};
    const vessel_body_state              state{.position = position, .rotation = rotation};
    const std::vector<vessel_body_state> others(map_structure_bodies(*vessel.layout).count - 1, state);
    build_vessel_bodies(*physics.world, vessel, state, others);
    const auto id = m_next_vessel++;
    physics.vessels.emplace(id, std::move(vessel));
    {
        std::scoped_lock lock(m_command_mutex);
        auto&            record = m_trees[value.id];
        record.wz_felled        = true;
        record.revision         = ++m_tree_revision;
        publish_felled_trees();
    }
    if (const auto found = physics.tree_colliders.find(value.id); found != physics.tree_colliders.end()) {
        if (found->second.handle)
            physics.world->destroy(found->second.handle);
        physics.tree_colliders.erase(found);
    }
    return chopped_part{id, 1};
}

auto game_state::part_within(const group_sim_physics& physics, const chopped_part& target, glm::dvec3 point, double reach) const -> bool {
    const auto found = physics.vessels.find(target.vessel);
    if (found == physics.vessels.end())
        return false;
    const auto& posed = *found->second.posed;
    const auto  part  = std::ranges::find(posed.parts, target.part, &structure_part::id);
    if (part == posed.parts.end() || !wz_choppable(posed, *part))
        return false;
    const auto frame = physics.world->get_world_transform(found->second.body);
    return part_bounds_distance(*part, glm::conjugate(frame.rotation) * glm::vec3{point - frame.position}) <= reach;
}

auto game_state::remove_vessel_part(group_sim_physics& physics, vessel_id id, structure_part_id part) -> void {
    auto& vessel = physics.vessels.at(id);
    if (vessel.layout->parts.size() == 1) {
        destroy_vessel_bodies(*physics.world, vessel);
        physics.vessels.erase(id);
        return;
    }
    if (vessel.inventories && find_part_inventories(*vessel.inventories, part)) {
        auto kept = *vessel.inventories;
        std::erase_if(kept, [&](const auto& entry) { return entry.part == part; });
        vessel.inventories = std::make_shared<const vessel_contents_list>(std::move(kept));
        ++vessel.inventory_revision;
    }
    auto layout = std::make_shared<structure_layout>(*vessel.layout);
    ++layout->revision;
    std::erase_if(layout->parts, [&](const auto& value) { return value.id == part; });
    std::erase_if(layout->welds, [&](const auto& weld) { return weld.ends[0].part == part || weld.ends[1].part == part; });
    std::erase_if(layout->connections, [&](const auto& connection) { return connection.ends[0].part == part || connection.ends[1].part == part; });
    const auto fallback = vessel.bodies.body_of(part);
    const auto offset   = recenter_structure(*layout);
    relayout_vessel(*physics.world, vessel, std::move(layout), fallback, offset);
}

auto game_state::chop_part(group_sim_physics& physics, character_walker_id character, const chopped_part& target, const chopping_module& axe) -> bool {
    auto&       vessel   = physics.vessels.at(target.vessel);
    const auto  part     = *std::ranges::find(vessel.posed->parts, target.part, &structure_part::id);
    const auto& kind     = part_definition(part.kind);
    const auto& chopped  = *find_module<choppable_module>(kind);
    const auto  geometry = part_geometry_of(part);
    const float damage   = part.damage + axe.work_per_stroke / (geometry->volume * chopped.work_per_cubic_metre);
    if (damage < 1) {
        auto layout = std::make_shared<structure_layout>(*vessel.layout);
        ++layout->revision;
        std::ranges::find(layout->parts, target.part, &structure_part::id)->damage = damage;
        vessel.layout                                                              = std::move(layout);
        refresh_posed_layout(*physics.world, vessel);
        return true;
    }

    const auto& walker   = physics.character_walkers.at(character);
    const auto  frame    = physics.world->get_world_transform(vessel.body);
    const auto  rotation = glm::normalize(frame.rotation * part.rotation);
    const auto  center   = frame.position + glm::dvec3{frame.rotation * part.position + rotation * (0.5f * (geometry->bounds_minimum + geometry->bounds_maximum))};
    const auto  here     = physics.world->motion(walker.body).center_of_mass;
    remove_vessel_part(physics, target.vessel, target.part);
    // Cut through at the root, the rest starts toppling away from the character.
    if (const auto found = physics.vessels.find(target.vessel); found != physics.vessels.end() && find_module<foundation_module>(kind)) {
        const auto up    = rotation * glm::vec3{0, 1, 0};
        auto       away  = glm::vec3{center - here};
        away            -= up * glm::dot(away, up);
        if (glm::length(away) < 1e-3f)
            away = rotation * glm::vec3{1, 0, 0};
        physics.world->add_velocity(found->second.body, {}, glm::normalize(glm::cross(up, away)) * k_topple_spin);
    }

    std::vector<item_stack> v_left;
    for (const auto& yield : chopped.yields) {
        auto count = static_cast<uint32_t>(geometry->volume * yield.per_cubic_metre);
        while (count && deliver_extracted(character, yield.item.index))
            --count;
        if (count)
            v_left.push_back(new_item_stack(yield.item.index, count));
    }
    if (!v_left.empty())
        lay_loose_items(physics, walker.faction, center, rotation, std::move(v_left));
    return false;
}
