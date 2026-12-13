#include "gameplay/game_state.hpp"

auto empty_inventories(container_kind kind) -> std::shared_ptr<const std::vector<inventory_instance>> {
    return std::make_shared<const std::vector<inventory_instance>>(inventory_definitions_of(kind).size());
}

namespace {
auto base_mass(container_kind kind) -> float { return kind == container_kind::character_walker ? k_character_walker_mass : k_cargo_crate_mass; }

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
    auto& physics = physics_group();
    struct holder {
        container_ref                                           ref;
        handle_rigid_body                                       body;
        std::shared_ptr<const std::vector<inventory_instance>>* p_inventories{};
        uint32_t*                                               p_revision{};
        std::vector<inventory_instance>                         draft;
    };
    const auto find_actor = [&](container_ref ref) -> std::optional<holder> {
        if (ref.kind == container_kind::character_walker)
            if (const auto found = physics.character_walkers.find(ref.id); found != physics.character_walkers.end())
                return holder{ref, found->second.body, &found->second.inventories, &found->second.inventory_revision, *found->second.inventories};
        if (ref.kind == container_kind::cargo_crate)
            if (const auto found = physics.cargo_crates.find(ref.id); found != physics.cargo_crates.end())
                return holder{ref, found->second.body, &found->second.inventories, &found->second.inventory_revision, *found->second.inventories};
        return std::nullopt;
    };
    const auto actor_of = [&](const inventory_address& address) -> std::optional<holder> {
        if (address.container.kind != container_kind::item)
            return find_actor(address.container);
        for (const auto& [id, walker] : physics.character_walkers)
            if (wz_holds_item(*walker.inventories, address.container.id))
                return find_actor({container_kind::character_walker, id});
        for (const auto& [id, crate] : physics.cargo_crates)
            if (wz_holds_item(*crate.inventories, address.container.id))
                return find_actor({container_kind::cargo_crate, id});
        return std::nullopt;
    };
    const auto commit = [&](holder& actor) {
        const auto mass      = base_mass(actor.ref.kind) + inventories_mass(actor.draft);
        *actor.p_inventories = std::make_shared<const std::vector<inventory_instance>>(std::move(actor.draft));
        ++*actor.p_revision;
        physics.world->set_mass(actor.body, static_cast<float>(mass));
    };
    const auto name_actor = [&](const holder& actor) {
        if (actor.ref.kind == container_kind::cargo_crate)
            result.crate = actor.ref.id;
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
        const auto location = locate_inventory(actor->draft, actor->ref, spawn->destination);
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
    const auto walker = physics.character_walkers.find(move.character);
    if (walker == physics.character_walkers.end()) {
        result.status = command_status::unknown_character;
        return;
    }
    if (walker->second.owner != player || !allowed_control_modes.may_pilot(player, walker->second.owner)) {
        result.status = command_status::not_owner;
        return;
    }
    auto source = actor_of(move.source), destination = actor_of(move.destination);
    if (!source || !destination) {
        result.status = command_status::unknown_container;
        return;
    }
    const auto here      = physics.world->get_world_transform(walker->second.body).position;
    const auto reachable = [&](const holder& actor) {
        if (actor.ref.kind == container_kind::character_walker)
            return actor.ref.id == move.character;
        return glm::length(physics.world->get_world_transform(actor.body).position - here) <= k_inventory_reach;
    };
    if (!reachable(*source) || !reachable(*destination)) {
        result.status = command_status::out_of_reach;
        return;
    }
    if (move.source == move.destination)
        return;
    const bool wz_same = source->ref == destination->ref;
    auto&      target  = wz_same ? *source : *destination;
    const auto from    = locate_inventory(source->draft, source->ref, move.source);
    auto       to      = locate_inventory(target.draft, target.ref, move.destination);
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
    to = locate_inventory(target.draft, target.ref, move.destination);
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
