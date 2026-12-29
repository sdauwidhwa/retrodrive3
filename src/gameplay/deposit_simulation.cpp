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
auto deliver_unit(physics_world& world, Holder& holder, item_kind item) -> bool {
    auto draft = *holder.inventories;
    if (!inventory_deliver(inventory_definitions_of(container_kind::character_walker), draft, new_item_stack(item, 1)))
        return false;
    const auto mass    = actor_definition_of(container_kind::character_walker).mass + static_cast<float>(inventories_mass(draft));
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
                const auto target = walker.action_behaviours & character_action_behaviour_bit<action_behaviour_extract>() ? walker.extract : std::nullopt;
                if (!target || target->kind != deposit_class::finite) {
                    walker.extract_progress = 0;
                    continue;
                }
                const auto& found       = cached_deposit(*target);
                const auto  here        = world.motion(walker.body).center_of_mass;
                const auto* p_extractor = found ? held_extractor(*walker.inventories, found->resource) : nullptr;
                if (!found || !p_extractor || deposit_taken(*target) >= found->content.count || glm::distance(here, found->center) - found->radius > p_extractor->reach) {
                    walker.extract_progress = 0;
                    continue;
                }
                if (++walker.extract_progress < engine.seconds_to_ticks(p_extractor->seconds_per_unit))
                    continue;
                walker.extract_progress = 0;
                if (deliver_unit(world, walker, found->content.kind))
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
                    progress        = 0;
                    const auto unit = new_item_stack(core->content.kind, 1);
                    bool       wz_delivered{};
                    for (auto& [other_id, other] : physics.vessels) {
                        const auto frame = world.get_world_transform(other.body);
                        for (const auto& stored : other.posed->parts) {
                            const auto owners = part_inventory_definitions(stored.kind);
                            if (owners.empty() || glm::distance(frame.position + glm::dvec3{frame.rotation * stored.position}, at) > p_drill->storage_reach)
                                continue;
                            const auto* p_held = other.inventories ? find_part_inventories(*other.inventories, stored.id) : nullptr;
                            auto        draft  = p_held ? p_held->inventories : std::vector<inventory_instance>(owners.size());
                            if (inventory_deliver(owners, draft, unit)) {
                                store_part_inventories(world, other, stored.id, std::move(draft));
                                settle_loose_items(physics, other_id);
                                wz_delivered = true;
                                break;
                            }
                        }
                        if (wz_delivered)
                            break;
                    }
                }
                std::erase_if(vessel.drill_progress, [&](const auto& item) { return std::ranges::none_of(vessel.layout->parts, [&](const auto& part) { return part.id == item.first; }); });
            }
        }
}
