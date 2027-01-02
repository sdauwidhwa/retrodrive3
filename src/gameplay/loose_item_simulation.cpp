#include "gameplay/game_content.hpp"
#include "gameplay/game_state.hpp"

namespace {
constexpr float k_loose_spacing   = 0.05f; // Between dropped objects, and between them and the character.
constexpr float k_drop_lift_limit = 2.5f;  // How far above its place a drop may be lifted clear of what lies there.

auto wz_loose_items(const structure_layout& layout) -> bool {
    return layout.parts.size() == 1 && layout.parts.front().kind == game_content().loose_items;
}
// The smallest whole number of centimetres whose cube holds the volume, within the part's range.
auto loose_items_edge(double volume) -> float {
    const auto& range       = std::get<cube_shape>(*part_definition(game_content().loose_items).shape.kind);
    auto        centimetres = static_cast<int>(std::ceil(range.edge_minimum * 100));
    while (centimetres < range.edge_maximum * 100 && static_cast<double>(centimetres) * centimetres * centimetres < volume * 1e6)
        ++centimetres;
    return std::clamp(static_cast<float>(centimetres) / 100, range.edge_minimum, range.edge_maximum);
}
// Delivers as many of the stack as fit, each part into the first inventory with room for it, and
// returns how many.
auto deliver_what_fits(std::span<const inventory_definition> owners, std::vector<inventory_instance>& inventories, const item_stack& stack) -> uint32_t {
    if (inventory_deliver(owners, inventories, stack))
        return stack.count;
    if (stack.id)
        return 0;
    uint32_t delivered{};
    while (delivered < stack.count) {
        // The most of what is left that fits somewhere lies between low, which fits, and high, which does not.
        uint32_t low{}, high = stack.count - delivered;
        auto     part = stack;
        while (high - low > 1) {
            part.count                                            = low + (high - low) / 2;
            auto trial                                            = inventories;
            (inventory_deliver(owners, trial, part) ? low : high) = part.count;
        }
        if (!low)
            break;
        part.count = low;
        inventory_deliver(owners, inventories, part);
        delivered += low;
    }
    return delivered;
}
auto contents_volume(std::span<const inventory_instance> inventories) -> double {
    double volume{};
    for (const auto& inventory : inventories)
        volume += inventory_volume(inventory);
    return volume;
}
}

auto game_state::spawn_loose_vessel(group_sim_physics& physics, faction_id faction, const structure_part& part, glm::dvec3 position, glm::quat rotation, glm::vec3 velocity, std::vector<inventory_instance> contents) -> vessel_id {
    if (!m_next_vessel)
        throw std::overflow_error("vessel identities exhausted");
    structure_layout layout{
        .parts = {{.id = 1, .kind = part.kind, .parameters = part.parameters, .material = part.material}}};
    position += glm::dvec3{rotation * recenter_structure(layout)};
    simulated_vessel vessel{.faction = faction, .layout = std::make_shared<structure_layout>(std::move(layout)), .carrier = carrier_at(physics, position)};
    if (std::ranges::any_of(contents, [](const inventory_instance& inventory) { return !inventory.content.empty(); })) {
        vessel.inventories        = std::make_shared<const vessel_contents_list>(vessel_contents_list{
            {.part = 1, .inventories = std::move(contents)}
        });
        vessel.inventory_revision = 1;
    }
    const vessel_body_state              state{.position = position, .rotation = rotation, .linear_velocity = velocity};
    const std::vector<vessel_body_state> others(map_structure_bodies(*vessel.layout).count - 1, state);
    build_vessel_bodies(*physics.world, vessel, state, others);
    const auto id = m_next_vessel++;
    physics.vessels.emplace(id, std::move(vessel));
    return id;
}

auto game_state::settle_loose_items(group_sim_physics& physics, vessel_id id) -> void {
    const auto found = physics.vessels.find(id);
    if (found == physics.vessels.end() || !wz_loose_items(*found->second.layout))
        return;
    auto& vessel = found->second;
    if (!vessel.inventories || vessel.inventories->empty()) {
        destroy_vessel_bodies(*physics.world, vessel);
        physics.vessels.erase(found);
        return;
    }
    const auto edge = loose_items_edge(contents_volume(vessel.inventories->front().inventories));
    if (vessel.layout->parts.front().parameters == std::vector{edge})
        return;
    auto layout = std::make_shared<structure_layout>(*vessel.layout);
    ++layout->revision;
    layout->parts.front().parameters = {edge};
    relayout_vessel(*physics.world, vessel, std::move(layout), 0, {});
}

auto game_state::apply_loose_item_command(player_id player, const game_command& command, command_result& result) -> void {
    result.character  = std::visit([](const auto& value) -> character_walker_id {
        if constexpr (requires { value.character; })
            return value.character;
        else
            return 0;
    },
                                   command);
    const auto walker = find_character_walker(result.character);
    if (!walker.p_walker) {
        result.status = command_status::unknown_character;
        return;
    }
    if (walker.p_walker->player != player || !allowed_control_modes.piloting) {
        result.status = command_status::not_owner;
        return;
    }
    auto&      physics = *walker.p_physics;
    auto&      world   = *physics.world;
    const auto here    = world.get_world_transform(walker.p_walker->body).position;
    const auto reach   = character_walker_capabilities_of().inventory_reach;

    if (const auto* p_pick = std::get_if<pick_up_command>(&command)) {
        result.vessel    = p_pick->vessel;
        const auto found = physics.vessels.find(p_pick->vessel);
        if (found == physics.vessels.end()) {
            result.status = command_status::unknown_vessel;
            return;
        }
        auto& vessel = found->second;
        if (vessel.layout->parts.size() != 1) {
            result.status = command_status::not_loose;
            return;
        }
        const auto  pose = world.get_world_transform(vessel.body);
        const auto& part = vessel.posed->parts.front();
        if (glm::length(pose.position + glm::dvec3{pose.rotation * part.position} - here) > reach) {
            result.status = command_status::out_of_reach;
            return;
        }
        auto carrier = *find_material_source({container_kind::character_walker, result.character});
        if (wz_loose_items(*vessel.layout)) {
            auto  pile  = *find_material_source({container_kind::vessel_part, p_pick->vessel, part.id});
            auto& lying = pile.draft.front().content;
            bool  wz_taken{};
            for (auto& stack : lying) {
                const auto taken  = deliver_what_fits(carrier.owners, carrier.draft, stack);
                stack.count      -= taken;
                wz_taken          = wz_taken || taken;
            }
            if (!wz_taken) {
                result.status = command_status::container_full;
                return;
            }
            std::erase_if(lying, [](const item_stack& stack) { return !stack.count; });
            commit_material_source(carrier);
            commit_material_source(pile);
            return;
        }
        const auto item = game_content().part_items[part.kind.value];
        if (!item) {
            result.status = command_status::not_storable;
            return;
        }
        if (vessel.faction != walker.p_walker->faction) {
            result.status = command_status::not_owner;
            return;
        }
        if (std::ranges::any_of(physics.character_walkers, [&](const auto& entry) { return entry.second.seat_vessel == p_pick->vessel; })) {
            result.status = command_status::seat_taken;
            return;
        }
        auto stored = new_item_stack(*item, 1, wz_container(*item) ? m_next_item : 0);
        if (stored.id && !m_next_item)
            throw std::overflow_error("item identities exhausted");
        stored.traits.material = part.material;
        if (const auto* p_held = vessel.inventories ? find_part_inventories(*vessel.inventories, part.id) : nullptr)
            stored.inventories = p_held->inventories;
        if (!inventory_deliver(carrier.owners, carrier.draft, stored)) {
            result.status = command_status::container_full;
            return;
        }
        if (stored.id)
            ++m_next_item;
        commit_material_source(carrier);
        destroy_vessel_bodies(world, vessel);
        physics.vessels.erase(found);
        return;
    }

    const auto& drop   = std::get<drop_item_command>(command);
    auto        source = find_address_source(drop.source);
    if (!source) {
        result.status = command_status::unknown_container;
        return;
    }
    if (!wz_within_inventory_reach(result.character, physics, here, *source)) {
        result.status = command_status::out_of_reach;
        return;
    }
    const auto from = locate_inventory(source->draft, source->owners, source->ref, drop.source);
    if (!from) {
        result.status = command_status::unknown_container;
        return;
    }
    auto& content = from->p_inventory->content;
    if (drop.stack >= content.size() || content[drop.stack].kind != drop.kind || drop.count > content[drop.stack].count) {
        result.status = command_status::stale_inventory;
        return;
    }
    const auto part         = game_content().item_parts[drop.kind.value];
    const bool wz_each_item = part || (rules.loose_items == loose_item_grouping::item && !content[drop.stack].id);
    if (vessel_count() + (wz_each_item ? drop.count : 1) > engine.vessels) {
        result.status = command_status::vessel_limit;
        return;
    }
    item_stack dropped;
    if (drop.count == content[drop.stack].count) {
        dropped = std::move(content[drop.stack]);
        content.erase(content.begin() + drop.stack);
    } else {
        dropped                    = content[drop.stack];
        dropped.count              = drop.count;
        content[drop.stack].count -= drop.count;
    }

    struct loose_piece {
        structure_part                  part;
        std::vector<inventory_instance> contents;
    };
    std::vector<loose_piece> v_pieces;
    const auto               lying_as_items = [&](item_stack stack) {
        const auto                      edge = loose_items_edge(item_volume(stack));
        std::vector<inventory_instance> contents(1);
        contents.front().content.push_back(std::move(stack));
        return loose_piece{
            .part     = {.id = 1, .kind = game_content().loose_items, .parameters = {edge}},
            .contents = std::move(contents)
        };
    };
    if (part && dropped.id)
        v_pieces.push_back({
            .part     = {.id = 1, .kind = *part, .material = dropped.traits.material},
            .contents = std::move(dropped.inventories)
        });
    else if (part)
        v_pieces.resize(dropped.count, {
                                           .part = {.id = 1, .kind = *part, .material = dropped.traits.material}
        });
    else if (rules.loose_items == loose_item_grouping::pile) {
        // Into the nearest pile within reach that admits it, other than the one it is dropped from.
        std::optional<material_source> pile;
        double                         nearest = reach;
        for (const auto& [id, vessel] : physics.vessels) {
            if (!wz_loose_items(*vessel.layout) || (source->ref.kind == container_kind::vessel_part && source->ref.id == id))
                continue;
            const auto distance = glm::length(world.get_world_transform(vessel.body).position - here);
            if (distance > nearest)
                continue;
            auto candidate = *find_material_source({container_kind::vessel_part, id, vessel.layout->parts.front().id});
            if (inventory_admits(candidate.owners.front(), candidate.draft.front(), dropped) != inventory_verdict::admitted)
                continue;
            pile    = std::move(candidate);
            nearest = distance;
        }
        if (pile) {
            inventory_insert(pile->draft.front(), std::move(dropped));
            result.vessel = pile->ref.id;
            commit_material_source(*source);
            commit_material_source(*pile);
            return;
        }
        v_pieces.push_back(lying_as_items(std::move(dropped)));
    } else if (!wz_each_item)
        v_pieces.push_back(lying_as_items(std::move(dropped)));
    else
        for (uint32_t i = 0; i < dropped.count; ++i) {
            auto one  = dropped;
            one.count = 1;
            v_pieces.push_back(lying_as_items(std::move(one)));
        }
    // A cube of pieces ahead of the character, its lowest layer at the character's centre, facing
    // as the character does; lifted above whatever lies there, as onto a heap.
    const auto& stance  = walker.p_walker->stance;
    const auto  forward = stance * glm::vec3{0, 0, 1}, up = stance * glm::vec3{0, 1, 0}, right = stance * glm::vec3{-1, 0, 0};
    const auto  bounds  = part_geometry_of(v_pieces.front().part);
    const auto  size    = bounds->bounds_maximum - bounds->bounds_minimum;
    const float spacing = std::max({size.x, size.y, size.z}) + k_loose_spacing;
    size_t      side    = 1;
    while (side * side * side < v_pieces.size())
        ++side;
    const auto              middle = static_cast<float>(side - 1) / 2;
    const auto              ahead  = here + glm::dvec3{forward * (k_character_walker_radius + k_loose_spacing + spacing * static_cast<float>(side) / 2)};
    std::vector<glm::dvec3> v_positions;
    for (float lift = 0;; lift += spacing) {
        if (lift > k_drop_lift_limit) {
            result.status = command_status::occupied_space;
            return;
        }
        v_positions.clear();
        bool wz_blocked{};
        for (size_t i = 0; i < v_pieces.size() && !wz_blocked; ++i) {
            const auto across = static_cast<float>(i % side) - middle, along = static_cast<float>(i / side % side) - middle, above = static_cast<float>(i / (side * side));
            v_positions.push_back(ahead + glm::dvec3{(right * across + forward * along + up * above) * spacing + up * lift});
            wz_blocked = placement_blocked(physics, 0, v_pieces[i].part, v_positions.back(), stance);
        }
        if (!wz_blocked)
            break;
    }
    commit_material_source(*source);
    const auto velocity = glm::vec3{world.motion(walker.p_walker->body).linear_velocity} + character_walker_reference(physics, *walker.p_walker) * walker.p_walker->look * glm::vec3{0, 0, drop.speed};
    for (size_t i = 0; i < v_pieces.size(); ++i) {
        const auto id = spawn_loose_vessel(physics, walker.p_walker->faction, v_pieces[i].part, v_positions[i], stance, velocity, std::move(v_pieces[i].contents));
        if (!i)
            result.vessel = id;
    }
}

auto game_state::lay_loose_items(group_sim_physics& physics, faction_id faction, glm::dvec3 at, glm::quat rotation, std::vector<item_stack> stacks) -> void {
    const auto&                                  owners = find_module<gameplay_container_module>(part_definition(game_content().loose_items))->inventories;
    std::vector<std::vector<inventory_instance>> v_piles;
    for (auto& stack : stacks)
        while (stack.count) {
            auto taken = v_piles.empty() ? 0 : deliver_what_fits(owners, v_piles.back(), stack);
            if (!taken) {
                v_piles.emplace_back(1);
                if (taken = deliver_what_fits(owners, v_piles.back(), stack); !taken)
                    break;
            }
            stack.count -= taken;
        }
    const auto up = rotation * glm::vec3{0, 1, 0};
    for (auto& contents : v_piles) {
        if (vessel_count() >= engine.vessels)
            return;
        const structure_part part{.id = 1, .kind = game_content().loose_items, .parameters = {loose_items_edge(contents_volume(contents))}};
        const float          step     = part.parameters.front() + k_loose_spacing;
        auto                 position = at;
        for (float lift = 0; lift <= k_drop_lift_limit && placement_blocked(physics, 0, part, position, rotation); lift += step)
            position = at + glm::dvec3{up * (lift + step)};
        spawn_loose_vessel(physics, faction, part, position, rotation, glm::vec3{physics.world->origin_velocity()}, std::move(contents));
    }
}
