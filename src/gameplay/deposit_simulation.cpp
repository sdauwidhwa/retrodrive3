#include "gameplay/game_state.hpp"

auto game_state::cached_deposit(deposit_id id) -> const std::optional<deposit>& {
    if (m_deposit_cache.size() >= 65536)
        m_deposit_cache.clear();
    auto found = m_deposit_cache.find(id);
    if (found == m_deposit_cache.end())
        found = m_deposit_cache.emplace(id, deposit_at(m_terrain_world.seed(), id)).first;
    return found->second;
}

auto game_state::take_from_deposit(deposit_id id) -> void {
    std::scoped_lock lock(m_command_mutex);
    auto&            state = m_deposits[id];
    ++state.taken;
    state.revision = ++m_deposit_revision;
}

auto game_state::deposit_taken(deposit_id id) const -> uint32_t {
    std::scoped_lock lock(m_command_mutex);
    const auto       found = m_deposits.find(id);
    return found == m_deposits.end() ? 0 : found->second.taken;
}

auto game_state::deposits_since(uint64_t revision) const -> std::vector<deposit_state> {
    std::scoped_lock           lock(m_command_mutex);
    std::vector<deposit_state> result;
    for (const auto& [id, state] : m_deposits)
        if (state.revision > revision)
            result.push_back({id, state.taken, state.revision});
    std::ranges::sort(result, {}, &deposit_state::revision);
    return result;
}

auto game_state::apply_server_deposits(std::span<const deposit_state> changed) -> void {
    if (!m_replica)
        throw std::logic_error("authority cannot import deposit state");
    std::scoped_lock lock(m_command_mutex);
    for (const auto& value : changed) {
        auto& state = m_deposits[value.id];
        if (value.revision > state.revision)
            state = {value.taken, value.revision};
        m_deposit_revision = std::max(m_deposit_revision, value.revision);
    }
}

namespace {
template <class Holder>
auto deliver_unit(physics_world& world, Holder& holder, container_kind kind, float base_mass, item_kind item) -> bool {
    auto draft = *holder.inventories;
    if (!inventory_deliver(inventory_definitions_of(kind), draft, new_item_stack(item, 1)))
        return false;
    const auto mass    = base_mass + static_cast<float>(inventories_mass(draft));
    holder.inventories = std::make_shared<const std::vector<inventory_instance>>(std::move(draft));
    ++holder.inventory_revision;
    world.set_mass(holder.body, mass);
    return true;
}
}

// Serial and in group then ID order, so the outcome does not depend on runtime jobs.
auto game_state::extract_deposits() -> void {
    const auto tick = m_tick_game_head;
    for (auto& tick_group : m_v_group_sim_tick)
        for (auto& physics : tick_group.v_group_sim_physics) {
            if (!physics.world)
                continue;
            auto& world = *physics.world;
            for (auto& [id, walker] : physics.character_walkers) {
                const auto target = tick < walker.control_until && !walker.station_vessel ? walker.extract : std::nullopt;
                if (!target || target->kind != deposit_class::finite) {
                    walker.extract_progress = 0;
                    continue;
                }
                const auto& found       = cached_deposit(*target);
                const auto  here        = world.motion(walker.body).center_of_mass;
                const auto* p_extractor = held_module<hand_extractor_module>(*walker.inventories);
                if (!found || !p_extractor || deposit_taken(*target) >= found->content.count || glm::distance(here, found->center) - found->radius > p_extractor->reach) {
                    walker.extract_progress = 0;
                    continue;
                }
                if (++walker.extract_progress < engine.seconds_to_ticks(p_extractor->seconds_per_unit))
                    continue;
                walker.extract_progress = 0;
                if (deliver_unit(world, walker, container_kind::character_walker, actor_definition_of(container_kind::character_walker).mass, found->content.kind))
                    take_from_deposit(*target);
            }
            for (auto& [id, vessel] : physics.vessels) {
                const auto pose  = world.get_world_transform(vessel.body);
                const auto speed = glm::length(world.motion(vessel.body).linear_velocity);
                for (const auto& part : vessel.posed->parts) {
                    const auto* p_drill = find_module<core_drill_module>(part_definition(part.kind));
                    if (!p_drill)
                        continue;
                    const bool moving   = speed >= p_drill->rest_speed;
                    auto&      progress = vessel.drill_progress[part.id];
                    if (moving) {
                        progress = 0;
                        continue;
                    }
                    const auto             at = pose.position + glm::dvec3{pose.rotation * part.position};
                    std::optional<deposit> core;
                    for (const auto cell : deposit_cells_near(at, p_drill->reach + 50, deposit_class::core))
                        if (const auto& candidate = cached_deposit(cell); candidate && glm::distance(at, candidate->center) - candidate->radius <= p_drill->reach) {
                            core = candidate;
                            break;
                        }
                    if (!core) {
                        progress = 0;
                        continue;
                    }
                    if (++progress < engine.seconds_to_ticks(p_drill->seconds_per_unit))
                        continue;
                    progress = 0;
                    for (auto& [crate_id, crate] : physics.cargo_crates)
                        if (glm::distance(world.get_world_transform(crate.body).position, at) <= p_drill->crate_reach &&
                            deliver_unit(world, crate, container_kind::cargo_crate, actor_definition_of(container_kind::cargo_crate).mass, core->content.kind))
                            break;
                }
                std::erase_if(vessel.drill_progress, [&](const auto& item) { return std::ranges::none_of(vessel.layout->parts, [&](const auto& part) { return part.id == item.first; }); });
            }
        }
}
