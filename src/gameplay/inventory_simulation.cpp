#include "gameplay/game_state.hpp"

auto empty_inventories(container_kind kind) -> std::shared_ptr<const std::vector<inventory_instance>> {
    return std::make_shared<const std::vector<inventory_instance>>(inventory_definitions_of(kind).size());
}

namespace {
auto base_mass(container_kind kind) -> float { return kind == container_kind::character_walker ? actor_definition_of(container_kind::character_walker).mass : actor_definition_of(container_kind::cargo_crate).mass; }

// An empty flexible container lying in a volume-limited inventory is folded and must be taken out to fill.
auto wz_packed(const inventory_location& location) -> bool {
    return location.p_owner && location.wz_owner_counted && wz_flexible(location.p_owner->kind) && wz_empty(*location.p_owner);
}

auto verdict_status(inventory_verdict verdict) -> command_status {
    switch (verdict) {
    case inventory_verdict::admitted:
        return command_status::applied;
    case inventory_verdict::refused:
        return command_status::item_refused;
    default:
        return command_status::container_full;
    }
}
}

auto game_state::apply_inventory_command(player_id player, const game_command& command, command_result& result) -> void {
    // A container at the top of its nesting: a character, a crate or a vessel part with storage.
    struct holder {
        container_ref                         ref;
        group_sim_physics*                    p_physics{};
        glm::dvec3                            position{}; // World centre, for reach.
        std::span<const inventory_definition> owners;
        std::vector<inventory_instance>       draft;
    };
    const auto find_actor = [&](container_ref ref) -> std::optional<holder> {
        if (ref.kind == container_kind::character_walker)
            if (const auto [p_physics, p_walker] = find_character_walker(ref.id); p_walker)
                return holder{ref, p_physics, p_physics->world->get_world_transform(p_walker->body).position, inventory_definitions_of(ref.kind), *p_walker->inventories};
        if (ref.kind == container_kind::cargo_crate)
            if (const auto [p_physics, p_crate] = find_cargo_crate(ref.id); p_crate)
                return holder{ref, p_physics, p_physics->world->get_world_transform(p_crate->body).position, inventory_definitions_of(ref.kind), *p_crate->inventories};
        if (ref.kind == container_kind::vessel_part)
            if (const auto [p_physics, p_vessel] = find_vessel(ref.id); p_vessel) {
                const auto part = std::ranges::lower_bound(p_vessel->posed->parts, ref.part, {}, &structure_part::id);
                if (part == p_vessel->posed->parts.end() || part->id != ref.part || part_inventory_definitions(part->kind).empty())
                    return std::nullopt;
                const auto  owners = part_inventory_definitions(part->kind);
                const auto  pose   = p_physics->world->get_world_transform(p_vessel->body);
                const auto* p_held = p_vessel->inventories ? find_part_inventories(*p_vessel->inventories, ref.part) : nullptr;
                return holder{ref, p_physics, pose.position + glm::dvec3{pose.rotation * part->position}, owners, p_held ? p_held->inventories : std::vector<inventory_instance>(owners.size())};
            }
        return std::nullopt;
    };
    const auto actor_of = [&](const inventory_address& address) -> std::optional<holder> {
        if (address.container.kind != container_kind::item)
            return find_actor(address.container);
        for (const auto& tick_group : m_v_group_sim_tick)
            for (const auto& physics : tick_group.v_group_sim_physics) {
                for (const auto& [id, walker] : physics.character_walkers)
                    if (wz_holds_item(*walker.inventories, address.container.id))
                        return find_actor({container_kind::character_walker, id});
                for (const auto& [id, crate] : physics.cargo_crates)
                    if (wz_holds_item(*crate.inventories, address.container.id))
                        return find_actor({container_kind::cargo_crate, id});
                for (const auto& [id, vessel] : physics.vessels)
                    if (vessel.inventories)
                        for (const auto& entry : *vessel.inventories)
                            if (wz_holds_item(entry.inventories, address.container.id))
                                return find_actor({container_kind::vessel_part, id, entry.part});
            }
        return std::nullopt;
    };
    const auto commit = [&](holder& actor) {
        auto& world = *actor.p_physics->world;
        if (actor.ref.kind == container_kind::vessel_part) {
            auto& vessel   = *find_vessel(actor.ref.id).p_vessel;
            auto  contents = vessel.inventories ? *vessel.inventories : vessel_contents_list{};
            auto  entry    = std::ranges::lower_bound(contents, actor.ref.part, {}, &part_inventories::part);
            if (entry == contents.end() || entry->part != actor.ref.part)
                entry = contents.insert(entry, {.part = actor.ref.part});
            entry->inventories = std::move(actor.draft);
            if (std::ranges::all_of(entry->inventories, [](const auto& inventory) { return inventory.content.empty(); }))
                contents.erase(entry);
            vessel.inventories = std::make_shared<const vessel_contents_list>(std::move(contents));
            ++vessel.inventory_revision;
            const auto body   = vessel.bodies.body_of(actor.ref.part);
            const auto handle = vessel.body_handle(body);
            if (world.wz_dynamic(handle))
                world.set_mass(handle, vessel_body_mass(vessel, body));
            return;
        }
        const auto mass = base_mass(actor.ref.kind) + inventories_mass(actor.draft);
        if (actor.ref.kind == container_kind::character_walker) {
            auto& walker       = *find_character_walker(actor.ref.id).p_walker;
            walker.inventories = std::make_shared<const std::vector<inventory_instance>>(std::move(actor.draft));
            ++walker.inventory_revision;
            world.set_mass(walker.body, static_cast<float>(mass));
        } else {
            auto& crate       = *find_cargo_crate(actor.ref.id).p_crate;
            crate.inventories = std::make_shared<const std::vector<inventory_instance>>(std::move(actor.draft));
            ++crate.inventory_revision;
            world.set_mass(crate.body, static_cast<float>(mass));
        }
    };
    const auto name_actor = [&](const holder& actor) {
        if (actor.ref.kind == container_kind::cargo_crate)
            result.crate = actor.ref.id;
        else if (actor.ref.kind == container_kind::vessel_part)
            result.vessel = actor.ref.id;
        else
            result.character = actor.ref.id;
    };

    if (const auto* spawn = std::get_if<spawn_item_command>(&command)) {
        if (!allowed_control_modes.spectator) {
            result.status = command_status::building_disabled;
            return;
        }
        auto actor = actor_of(spawn->destination);
        if (!actor) {
            result.status = command_status::unknown_container;
            return;
        }
        name_actor(*actor);
        const auto location = locate_inventory(actor->draft, actor->owners, actor->ref, spawn->destination);
        if (!location) {
            result.status = command_status::unknown_container;
            return;
        }
        if (!m_next_item)
            throw std::overflow_error("item identities exhausted");
        auto stack = new_item_stack(spawn->kind, spawn->count, wz_container(spawn->kind) ? m_next_item : 0);
        if (wz_packed(*location)) {
            result.status = command_status::container_packed;
            return;
        }
        if (result.status = verdict_status(inventory_admits(*location->p_definition, *location->p_inventory, stack)); result.status != command_status::applied)
            return;
        if (stack.id)
            ++m_next_item;
        inventory_insert(*location->p_inventory, std::move(stack));
        commit(*actor);
        return;
    }

    const auto& move  = std::get<move_item_command>(command);
    result.character  = move.character;
    const auto walker = find_character_walker(move.character);
    if (!walker.p_walker) {
        result.status = command_status::unknown_character;
        return;
    }
    if (walker.p_walker->player != player || !allowed_control_modes.piloting) {
        result.status = command_status::not_owner;
        return;
    }
    auto source = actor_of(move.source), destination = actor_of(move.destination);
    if (!source || !destination) {
        result.status = command_status::unknown_container;
        return;
    }
    const auto here      = walker.p_physics->world->get_world_transform(walker.p_walker->body).position;
    const auto reachable = [&](const holder& actor) {
        if (actor.ref.kind == container_kind::character_walker)
            return actor.ref.id == move.character;
        return actor.p_physics == walker.p_physics && glm::length(actor.position - here) <= character_walker_capabilities_of().inventory_reach;
    };
    if (!reachable(*source) || !reachable(*destination)) {
        result.status = command_status::out_of_reach;
        return;
    }
    if (move.source == move.destination)
        return;
    const bool wz_same = source->ref == destination->ref;
    auto&      target  = wz_same ? *source : *destination;
    const auto from    = locate_inventory(source->draft, source->owners, source->ref, move.source);
    auto       to      = locate_inventory(target.draft, target.owners, target.ref, move.destination);
    if (!from || !to) {
        result.status = command_status::unknown_container;
        return;
    }
    auto& content = from->p_inventory->content;
    if (move.stack >= content.size() || content[move.stack].kind != move.kind || move.count > content[move.stack].count) {
        result.status = command_status::stale_inventory;
        return;
    }
    if (content[move.stack].id && std::ranges::contains(to->v_lineage, content[move.stack].id)) {
        result.status = command_status::item_refused;
        return;
    }
    item_stack moved;
    if (move.count == content[move.stack].count) {
        moved = std::move(content[move.stack]);
        content.erase(content.begin() + move.stack);
    } else {
        moved                      = content[move.stack];
        moved.count                = move.count;
        content[move.stack].count -= move.count;
    }
    to = locate_inventory(target.draft, target.owners, target.ref, move.destination);
    if (!to) {
        result.status = command_status::unknown_container;
        return;
    }
    if (wz_packed(*to)) {
        result.status = command_status::container_packed;
        return;
    }
    if (result.status = verdict_status(inventory_admits(*to->p_definition, *to->p_inventory, moved)); result.status != command_status::applied)
        return;
    inventory_insert(*to->p_inventory, std::move(moved));
    commit(*source);
    if (!wz_same)
        commit(*destination);
}
