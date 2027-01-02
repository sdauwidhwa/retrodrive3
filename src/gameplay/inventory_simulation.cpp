#include "gameplay/game_content.hpp"
#include "gameplay/game_state.hpp"

auto game_state::store_part_inventories(physics_world& world, simulated_vessel& vessel, structure_part_id part, std::vector<inventory_instance> inventories) -> void {
    auto contents = vessel.inventories ? *vessel.inventories : vessel_contents_list{};
    auto entry    = std::ranges::lower_bound(contents, part, {}, &part_inventories::part);
    if (entry == contents.end() || entry->part != part)
        entry = contents.insert(entry, {.part = part});
    entry->inventories = std::move(inventories);
    if (std::ranges::all_of(entry->inventories, [](const auto& inventory) { return inventory.content.empty(); }))
        contents.erase(entry);
    vessel.inventories = std::make_shared<const vessel_contents_list>(std::move(contents));
    ++vessel.inventory_revision;
    const auto body   = vessel.bodies.body_of(part);
    const auto handle = vessel.body_handle(body);
    if (world.wz_dynamic(handle))
        world.set_mass(handle, vessel_body_mass(vessel, body));
}

auto empty_inventories(container_kind kind) -> std::shared_ptr<const std::vector<inventory_instance>> {
    return std::make_shared<const std::vector<inventory_instance>>(inventory_definitions_of(kind).size());
}

namespace {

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

auto game_state::find_material_source(container_ref ref) -> std::optional<material_source> {
    if (ref.kind == container_kind::character_walker)
        if (const auto [p_physics, p_walker] = find_character_walker(ref.id); p_walker)
            return material_source{ref, p_physics, p_physics->world->get_world_transform(p_walker->body).position, inventory_definitions_of(ref.kind), *p_walker->inventories};
    if (ref.kind == container_kind::vessel_part)
        if (const auto [p_physics, p_vessel] = find_vessel(ref.id); p_vessel) {
            const auto part = std::ranges::lower_bound(p_vessel->posed->parts, ref.part, {}, &structure_part::id);
            if (part == p_vessel->posed->parts.end() || part->id != ref.part || part_inventory_definitions(part->kind).empty())
                return std::nullopt;
            const auto  owners = part_inventory_definitions(part->kind);
            const auto  pose   = p_physics->world->get_world_transform(p_vessel->body);
            const auto* p_held = p_vessel->inventories ? find_part_inventories(*p_vessel->inventories, ref.part) : nullptr;
            return material_source{ref, p_physics, pose.position + glm::dvec3{pose.rotation * part->position}, owners, p_held ? p_held->inventories : std::vector<inventory_instance>(owners.size())};
        }
    return std::nullopt;
}

auto game_state::find_address_source(const inventory_address& address) -> std::optional<material_source> {
    if (address.container.kind != container_kind::item)
        return find_material_source(address.container);
    for (const auto& tick_group : m_v_group_sim_tick)
        for (const auto& physics : tick_group.v_group_sim_physics) {
            for (const auto& [id, walker] : physics.character_walkers)
                if (wz_holds_item(*walker.inventories, address.container.id))
                    return find_material_source({container_kind::character_walker, id});
            for (const auto& [id, vessel] : physics.vessels)
                if (vessel.inventories)
                    for (const auto& entry : *vessel.inventories)
                        if (wz_holds_item(entry.inventories, address.container.id))
                            return find_material_source({container_kind::vessel_part, id, entry.part});
        }
    return std::nullopt;
}

auto game_state::wz_within_inventory_reach(character_walker_id character, const group_sim_physics& physics, glm::dvec3 position, const material_source& source) -> bool {
    if (source.ref.kind == container_kind::character_walker)
        return source.ref.id == character;
    return source.p_physics == &physics && glm::length(source.position - position) <= character_walker_capabilities_of().inventory_reach;
}

auto game_state::material_sources(character_walker_id character) -> std::vector<material_source> {
    std::vector<material_source> sources;
    const auto                   walker = find_character_walker(character);
    if (!walker.p_walker)
        return sources;
    sources.push_back(*find_material_source({container_kind::character_walker, character}));
    const auto here = sources.front().position;
    for (const auto& [id, vessel] : walker.p_physics->vessels) {
        const auto pose = walker.p_physics->world->get_world_transform(vessel.body);
        for (const auto& part : vessel.posed->parts)
            if (wz_shared_storage(part.kind) && glm::length(pose.position + glm::dvec3{pose.rotation * part.position} - here) <= character_walker_capabilities_of().inventory_reach)
                sources.push_back(*find_material_source({container_kind::vessel_part, id, part.id}));
    }
    return sources;
}

auto game_state::commit_material_source(material_source& source) -> void {
    auto& world = *source.p_physics->world;
    if (source.ref.kind == container_kind::vessel_part) {
        store_part_inventories(world, *find_vessel(source.ref.id).p_vessel, source.ref.part, std::move(source.draft));
        settle_loose_items(*source.p_physics, source.ref.id);
        return;
    }
    auto&      walker  = *find_character_walker(source.ref.id).p_walker;
    const auto mass    = actor_definition_of(container_kind::character_walker).mass + inventories_mass(source.draft);
    walker.inventories = std::make_shared<const std::vector<inventory_instance>>(std::move(source.draft));
    ++walker.inventory_revision;
    world.set_mass(walker.body, static_cast<float>(mass));
}

auto game_state::take_materials(std::vector<material_source>& sources, const recipe_stack& input, double scale, std::vector<item_stack>& taken) -> bool {
    auto need = recipe_need_of(input, scale);
    for (auto& source : sources) {
        if (need.met())
            break;
        const auto before = taken.size();
        take_recipe_input(source.draft, input, need, taken);
        source.wz_touched = source.wz_touched || taken.size() > before;
    }
    return need.met();
}

auto game_state::deliver_materials(std::vector<material_source>& sources, const item_stack& stack) -> bool {
    for (auto& source : sources)
        if (inventory_deliver(source.owners, source.draft, stack)) {
            source.wz_touched = true;
            return true;
        }
    return false;
}

auto game_state::deliver_output(std::vector<material_source>& sources, const item_stack& made) -> bool {
    if (!wz_container(made.kind))
        return deliver_materials(sources, made);
    for (uint32_t i = 0; i < made.count; ++i) {
        if (!m_next_item)
            throw std::overflow_error("item identities exhausted");
        auto stack  = made;
        stack.count = 1;
        stack.id    = m_next_item++;
        if (!deliver_materials(sources, stack))
            return false;
    }
    return true;
}

auto game_state::builder_near(player_id player, glm::dvec3 site) -> std::optional<character_walker_id> {
    std::optional<character_walker_id> nearest;
    double                             best = character_walker_capabilities_of().build_reach;
    for (const auto& tick_group : m_v_group_sim_tick)
        for (const auto& physics : tick_group.v_group_sim_physics)
            for (const auto& [id, walker] : physics.character_walkers)
                if (walker.player == player)
                    if (const auto distance = glm::length(physics.world->get_world_transform(walker.body).position - site); distance <= best) {
                        best    = distance;
                        nearest = id;
                    }
    return nearest;
}

auto game_state::take_construction_materials(std::vector<material_source>& sources, structure_part& part, std::vector<inventory_instance>& contents) -> command_status {
    if (const auto item = game_content().part_items[part.kind.value]) {
        if (wz_container(*item))
            for (auto& source : sources)
                if (auto stored = inventory_take_container(source.draft, *item)) {
                    source.wz_touched = true;
                    contents          = std::move(stored->inventories);
                    part.material     = std::move(stored->traits.material);
                    return command_status::applied;
                }
        if (!wz_container(*item))
            for (auto& source : sources)
                if (std::vector<item_stack> taken; inventory_take(source.draft, *item, 1, &taken)) {
                    source.wz_touched = true;
                    part.material     = std::move(taken.front().traits.material);
                    return command_status::applied;
                }
    }
    const auto first_item = m_next_item;
    const auto scale      = construction_scale(part);
    auto       status     = command_status::no_construction_recipe;
    for (const auto& recipe : game_content().recipes) {
        if (!wz_recipe_builds(recipe, part.kind))
            continue;
        status                        = command_status::missing_materials;
        auto                    trial = sources;
        std::vector<item_stack> taken;
        if (!std::ranges::all_of(recipe.inputs, [&](const recipe_stack& input) { return take_materials(trial, input, scale, taken); }))
            continue;
        // One of the part is the part being built; the rest of what the recipe makes goes to the sources.
        bool       wz_built{}, wz_delivered{true};
        const auto item = game_content().part_items[part.kind.value];
        for (auto made : recipe_makes(recipe, taken)) {
            if (!wz_built && item && made.kind == *item) {
                wz_built = true;
                --made.count;
            }
            if (made.count)
                wz_delivered = wz_delivered && deliver_output(trial, made);
        }
        if (!wz_delivered) {
            m_next_item = first_item;
            status      = command_status::container_full;
            continue;
        }
        sources = std::move(trial);
        if (const auto use = part_definition(part.kind).use; use != material_use::none)
            part.material = blended_material(taken, use);
        return command_status::applied;
    }
    return status;
}

auto game_state::apply_inventory_command(player_id player, const game_command& command, command_result& result) -> void {
    using holder          = material_source;
    const auto actor_of   = [&](const inventory_address& address) { return find_address_source(address); };
    const auto commit     = [&](holder& actor) { commit_material_source(actor); };
    const auto name_actor = [&](const holder& actor) {
        if (actor.ref.kind == container_kind::vessel_part)
            result.vessel = actor.ref.id;
        else
            result.character = actor.ref.id;
    };

    if (const auto* spawn = std::get_if<spawn_item_command>(&command)) {
        if (!allowed_control_modes.wz_debug_free_camera) {
            result.status = command_status::debug_free_camera_required;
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

    if (const auto* craft = std::get_if<craft_recipe_command>(&command)) {
        result.character  = craft->character;
        const auto walker = find_character_walker(craft->character);
        if (!walker.p_walker) {
            result.status = command_status::unknown_character;
            return;
        }
        if (walker.p_walker->player != player || !allowed_control_modes.piloting) {
            result.status = command_status::not_owner;
            return;
        }
        const auto& recipe = recipe_definition_of(craft->recipe);
        if (wz_recipe_built_in_place(recipe)) {
            result.status = command_status::built_in_place_only;
            return;
        }
        if (recipe.work > 0) {
            result.status = command_status::no_crafting_environment;
            return;
        }
        const auto environment = recipe.environment.index;
        const auto provides    = [&](const auto& modules) {
            return std::ranges::any_of(modules, [&](const auto& module) {
                const auto* p_environment = std::get_if<crafting_environment_module>(&module);
                return p_environment && p_environment->environment.index == environment;
            });
        };
        const auto holds = [&](this const auto& self, const std::vector<inventory_instance>& inventories) -> bool {
            return std::ranges::any_of(inventories, [&](const inventory_instance& inventory) {
                return std::ranges::any_of(inventory.content, [&](const item_stack& stack) { return provides(item_definition_of(stack.kind).modules) || self(stack.inventories); });
            });
        };
        bool       wz_environment = game_content().crafting_environments[environment.value].wz_always_available || holds(*walker.p_walker->inventories);
        const auto here           = walker.p_physics->world->get_world_transform(walker.p_walker->body).position;
        for (const auto& [id, vessel] : walker.p_physics->vessels) {
            const auto pose = walker.p_physics->world->get_world_transform(vessel.body);
            for (const auto& part : vessel.posed->parts)
                wz_environment = wz_environment || (glm::length(pose.position + glm::dvec3{pose.rotation * part.position} - here) <= character_walker_capabilities_of().inventory_reach && provides(part_definition(part.kind).modules));
        }
        if (!wz_environment) {
            result.status = command_status::no_crafting_environment;
            return;
        }
        auto                    sources = material_sources(craft->character);
        std::vector<item_stack> taken;
        for (const auto& input : recipe.inputs)
            if (!take_materials(sources, input, 1, taken)) {
                result.status = command_status::missing_materials;
                return;
            }
        const auto first_item = m_next_item;
        for (const auto& made : recipe_makes(recipe, taken))
            if (!deliver_output(sources, made)) {
                m_next_item   = first_item;
                result.status = command_status::container_full;
                return;
            }
        for (auto& source : sources)
            if (source.wz_touched)
                commit_material_source(source);
        return;
    }

    if (const auto* choice = std::get_if<set_machine_recipe_command>(&command)) {
        result.character  = choice->character;
        result.vessel     = choice->vessel;
        const auto walker = find_character_walker(choice->character);
        if (!walker.p_walker) {
            result.status = command_status::unknown_character;
            return;
        }
        if (walker.p_walker->player != player || !allowed_control_modes.piloting) {
            result.status = command_status::not_owner;
            return;
        }
        const auto machine = find_material_source({container_kind::vessel_part, choice->vessel, choice->part});
        if (!machine) {
            result.status = command_status::unknown_container;
            return;
        }
        if (!wz_within_inventory_reach(choice->character, *walker.p_physics, walker.p_physics->world->get_world_transform(walker.p_walker->body).position, *machine)) {
            result.status = command_status::out_of_reach;
            return;
        }
        auto&      vessel = *find_vessel(choice->vessel).p_vessel;
        const auto state  = crafting_machine_state{.part = choice->part, .recipe = choice->recipe.value_or(recipe_kind{})};
        if (choice->recipe && !valid_crafting_machine(*vessel.layout, state)) {
            result.status = command_status::no_crafting_environment;
            return;
        }
        const auto entry    = std::ranges::lower_bound(vessel.crafting_machines, choice->part, {}, &crafting_machine_state::part);
        const bool wz_found = entry != vessel.crafting_machines.end() && entry->part == choice->part;
        if (!choice->recipe) {
            if (wz_found)
                vessel.crafting_machines.erase(entry);
        } else if (!wz_found)
            vessel.crafting_machines.insert(entry, state);
        else if (entry->recipe != state.recipe)
            *entry = state;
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
    const auto reachable = [&](const holder& actor) { return wz_within_inventory_reach(move.character, *walker.p_physics, here, actor); };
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
