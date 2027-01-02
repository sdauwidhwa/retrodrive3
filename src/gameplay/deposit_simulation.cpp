#include "gameplay/character_walker.hpp"
#include "gameplay/game_content.hpp"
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

auto game_state::find_tree(tree_id id) const -> std::optional<tree> {
    const auto cell  = trees_in_cell(id.cell);
    const auto found = std::ranges::lower_bound(*cell, id.index, {}, [](const tree& value) { return value.id.index; });
    if (found == cell->end() || found->id.index != id.index)
        return std::nullopt;
    return *found;
}

auto game_state::snap_from_tree(tree_id id) -> void {
    std::scoped_lock lock(m_command_mutex);
    auto&            state = m_trees[id];
    ++state.snapped;
    state.revision = ++m_tree_revision;
}

auto game_state::tree_snapped(tree_id id) const -> uint32_t {
    std::scoped_lock lock(m_command_mutex);
    const auto       found = m_trees.find(id);
    return found == m_trees.end() ? 0 : found->second.snapped;
}

auto game_state::trees_since(uint64_t revision) const -> std::vector<tree_state> {
    std::scoped_lock        lock(m_command_mutex);
    std::vector<tree_state> result;
    for (const auto& [id, state] : m_trees)
        if (state.revision > revision)
            result.push_back({id, state.snapped, state.revision, state.wz_felled});
    std::ranges::sort(result, {}, &tree_state::revision);
    return result;
}

auto game_state::apply_server_trees(std::span<const tree_state> changed) -> void {
    if (!m_replica)
        throw std::logic_error("authority cannot import tree state");
    std::scoped_lock lock(m_command_mutex);
    for (const auto& value : changed) {
        auto& state = m_trees[value.id];
        if (value.revision > state.revision)
            state = {value.snapped, value.revision, value.wz_felled};
        m_tree_revision = std::max(m_tree_revision, value.revision);
    }
    publish_felled_trees();
}

auto game_state::deliver_extracted(character_walker_id character, const item_stack& unit) -> bool {
    auto sources = material_sources(character);
    for (auto& source : sources) {
        bool wz_delivered = false;
        if (source.ref.kind == container_kind::vessel_part && find_vessel(source.ref.id).p_vessel->posed->parts.front().kind == game_content().loose_items) {
            auto& lying = source.draft.front();
            for (auto& stack : lying.content)
                if (stack.id && inventory_deliver(item_definition_of(stack.kind).inventories, stack.inventories, unit)) {
                    wz_delivered = inventory_volume(lying) <= source.owners.front().capacity_volume;
                    break;
                }
        } else
            wz_delivered = inventory_deliver(source.owners, source.draft, unit);
        if (wz_delivered) {
            commit_material_source(source);
            return true;
        }
    }
    return false;
}

auto game_state::run_excavators(group_sim_physics& physics, simulated_vessel& vessel) -> void {
    std::vector<excavator_state> v_digging;
    const auto                   pose = physics.world->get_world_transform(vessel.body);
    for (const auto& part : vessel.posed->parts) {
        const auto* p_excavator = find_module<excavator_module>(part_definition(part.kind));
        if (!p_excavator)
            continue;
        const auto at       = pose.position + glm::dvec3{pose.rotation * part.position};
        const auto distance = [&](const deposit& value) { return glm::distance(at, value.center) - value.radius; };
        const auto diggable = [&](deposit_id id) -> std::optional<deposit> {
            const auto& found = cached_deposit(id);
            return found && distance(*found) <= p_excavator->reach && deposit_taken(id) < found->content.count ? found : std::nullopt;
        };
        const auto      owners  = part_inventory_definitions(part.kind);
        const auto*     p_held  = vessel.inventories ? find_part_inventories(*vessel.inventories, part.id) : nullptr;
        auto            held    = p_held ? p_held->inventories : std::vector<inventory_instance>(owners.size());
        const auto      last    = std::ranges::find(vessel.excavators, part.id, &excavator_state::part);
        excavator_state digging = last != vessel.excavators.end() ? *last : excavator_state{.part = part.id};
        if (last != vessel.excavators.end()) {
            bool wz_dug = false;
            while (true) {
                const auto from = diggable(digging.deposit);
                if (!from || digging.work < p_excavator->work_per_unit / from->ease || !inventory_deliver(owners, held, deposit_unit(*from)))
                    break;
                take_from_deposit(digging.deposit);
                digging.work -= p_excavator->work_per_unit / from->ease;
                wz_dug        = true;
            }
            if (wz_dug)
                store_part_inventories(*physics.world, vessel, part.id, held);
        }
        auto next = last != vessel.excavators.end() ? diggable(digging.deposit) : std::nullopt;
        if (!next) {
            // Cells reach past the deposits in them, whose bodies may stand up to this far out.
            constexpr double k_radius_most = 3;
            for (const auto id : deposit_cells_near(at, p_excavator->reach + k_radius_most, deposit_class::finite))
                if (const auto found = diggable(id); found && (!next || distance(*found) < distance(*next)))
                    next = found;
        }
        if (!next || !inventory_deliver(owners, held, deposit_unit(*next)))
            continue;
        digging.deposit = next->id;
        v_digging.push_back(digging);
    }
    std::ranges::sort(v_digging, {}, &excavator_state::part);
    vessel.excavators = std::move(v_digging);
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
                // Until its action state lets it work, a gathering character waits.
                const auto                      target = walker.action_behaviours & character_action_behaviour_bit<action_behaviour_extract>() ? walker.extract : std::nullopt;
                const auto                      here   = world.motion(walker.body).center_of_mass;
                std::optional<item_stack>       unit;
                std::optional<chopping_module>  axe;
                std::optional<repairing_module> hammer;
                const auto*                     p_tool = held_stack(*walker.inventories, id, walker.held_main_hand);
                const auto                      power  = p_tool ? power_factor(p_tool->traits.material.qualities) : 1.0f;
                const auto                      swing  = [&](const chopping_module& with) {
                    axe                   = with;
                    axe->work_per_stroke *= power;
                };
                double seconds_per_unit{};
                if (const auto* p_deposit = target ? std::get_if<deposit_id>(&*target) : nullptr; p_deposit && p_deposit->kind == deposit_class::finite) {
                    const auto& found       = cached_deposit(*p_deposit);
                    const auto* p_extractor = found ? held_extractor(*walker.inventories, id, walker.held_main_hand, found->resource) : nullptr;
                    if (p_extractor && deposit_taken(*p_deposit) < found->content.count && glm::distance(here, found->center) - found->radius <= p_extractor->reach) {
                        unit             = deposit_unit(*found);
                        seconds_per_unit = p_extractor->seconds_per_unit / (found->ease * power);
                    }
                } else if (const auto* p_tree = target ? std::get_if<tree_id>(&*target) : nullptr) {
                    const auto  found  = find_tree(*p_tree);
                    const auto& hands  = character_walker_capabilities_of().bare_hands;
                    const auto* p_held = held_chopper(*walker.inventories, id, walker.held_main_hand);
                    if (!found || tree_felled(*p_tree))
                        ;
                    else if (p_held && tree_trunk_distance(*found, here) <= p_held->reach) {
                        swing(*p_held);
                        seconds_per_unit = p_held->seconds_per_stroke;
                    } else if (wz_bare_hands(*walker.inventories, id, walker.held_main_hand) && tree_trunk_distance(*found, here) <= hands.reach)
                        if (const auto snapped = tree_snapped(*p_tree); snapped < tree_snap_count(*found)) {
                            unit             = new_item_stack(tree_snapped_item(*found, snapped), 1);
                            seconds_per_unit = hands.seconds_per_unit;
                        }
                } else if (const auto* p_part = target ? std::get_if<chopped_part>(&*target) : nullptr) {
                    const auto* p_held = held_chopper(*walker.inventories, id, walker.held_main_hand);
                    if (p_held && part_within(physics, *p_part, here, p_held->reach)) {
                        swing(*p_held);
                        seconds_per_unit = p_held->seconds_per_stroke;
                    }
                } else if (const auto* p_repaired = target ? std::get_if<repaired_part>(&*target) : nullptr) {
                    const auto* p_held = held_repairer(*walker.inventories, id, walker.held_main_hand);
                    if (p_held && wz_repairable(physics, *p_repaired, here, p_held->reach)) {
                        hammer                     = *p_held;
                        hammer->repair_per_stroke *= power;
                        seconds_per_unit           = p_held->seconds_per_stroke;
                    }
                }
                if (!unit && !axe && !hammer) {
                    if (target)
                        walker.extract.reset();
                    walker.extract_progress = 0;
                    walker.extract_fraction = 0;
                    continue;
                }
                const auto ticks        = engine.seconds_to_ticks(seconds_per_unit);
                walker.extract_fraction = static_cast<float>(std::min(walker.extract_progress + 1, ticks)) / static_cast<float>(std::max<uint64_t>(ticks, 1));
                if (++walker.extract_progress < ticks)
                    continue;
                walker.extract_progress = 0;
                if (hammer) {
                    if (!repair_part(physics, std::get<repaired_part>(*target), *hammer))
                        walker.extract.reset();
                    continue;
                }
                if (axe) {
                    // The first stroke on a standing tree fells it and lands on its root.
                    auto part = std::get_if<chopped_part>(&*target) ? std::optional{std::get<chopped_part>(*target)} : fell_tree(physics, *find_tree(std::get<tree_id>(*target)));
                    if (!part || !chop_part(physics, id, *part, *axe))
                        walker.extract.reset();
                    else
                        walker.extract = *part;
                    continue;
                }
                if (!deliver_extracted(id, *unit)) {
                    walker.extract.reset();
                    continue;
                }
                if (const auto* p_deposit = std::get_if<deposit_id>(&*target))
                    take_from_deposit(*p_deposit);
                else
                    snap_from_tree(std::get<tree_id>(*target));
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
                    if (++progress < engine.seconds_to_ticks(p_drill->seconds_per_unit / core->ease))
                        continue;
                    progress        = 0;
                    const auto unit = deposit_unit(*core);
                    bool       wz_delivered{};
                    for (auto& [other_id, other] : physics.vessels) {
                        const auto frame = world.get_world_transform(other.body);
                        for (const auto& stored : other.posed->parts) {
                            const auto owners = part_inventory_definitions(stored.kind);
                            if (!wz_shared_storage(stored.kind) || glm::distance(frame.position + glm::dvec3{frame.rotation * stored.position}, at) > p_drill->storage_reach)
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
                run_excavators(physics, vessel);
                std::erase_if(vessel.drill_progress, [&](const auto& item) { return std::ranges::none_of(vessel.layout->parts, [&](const auto& part) { return part.id == item.first; }); });
            }
        }
}
