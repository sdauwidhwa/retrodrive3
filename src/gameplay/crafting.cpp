#include "gameplay/crafting.hpp"
#include "gameplay/game_content.hpp"

auto recipe_definition_of(recipe_kind kind) -> const recipe_definition& { return game_content().recipes.at(kind.value); }

auto recipe_stack_item(const recipe_stack& stack) -> item_kind { return stack.item ? stack.item->index : *game_content().part_items.at(stack.part->index.value); }

auto recipe_stack_name(const recipe_stack& stack) -> std::string_view { return stack.item ? item_definition_of(stack.item->index).name : std::string_view{part_definition(stack.part->index).name}; }

auto wz_recipe_built_in_place(const recipe_definition& recipe) -> bool {
    return std::ranges::any_of(recipe.outputs, [](const recipe_stack& stack) { return stack.part && !game_content().part_items.at(stack.part->index.value); });
}

auto wz_recipe_builds(const recipe_definition& recipe, part_kind kind) -> bool {
    return std::ranges::any_of(recipe.outputs, [&](const recipe_stack& stack) { return stack.part && stack.part->index == kind; });
}

auto construction_scale(const structure_part& part) -> double {
    if (part.parameters.empty())
        return 1;
    const structure_part smallest{.kind = part.kind, .parameters = minimum_part_parameters(part.kind)};
    return double{part_mass(part)} / part_mass(smallest);
}

auto construction_count(uint32_t count, double scale) -> uint32_t { return static_cast<uint32_t>(std::ceil(count * scale - 1e-6)); }

auto run_machine_recipe(const recipe_definition& recipe, part_kind machine, std::vector<inventory_instance>& inventories, item_id& next_item) -> machine_run {
    std::vector<inventory_instance> staging{inventories.at(0)}, output{inventories.at(1)};
    for (const auto& input : recipe.inputs)
        if (inventory_take(staging, recipe_stack_item(input), input.count) != input.count)
            return machine_run::missing_inputs;
    const auto owners = part_inventory_definitions(machine).subspan(1, 1);
    auto       next   = next_item;
    for (const auto& made : recipe.outputs) {
        const auto kind        = recipe_stack_item(made);
        const bool wz_contains = wz_container(kind);
        for (uint32_t i = 0; i < (wz_contains ? made.count : 1); ++i) {
            if (!next)
                throw std::overflow_error("item identities exhausted");
            if (!inventory_deliver(owners, output, wz_contains ? new_item_stack(kind, 1, next++) : new_item_stack(kind, made.count)))
                return machine_run::output_full;
        }
    }
    inventories[0] = std::move(staging.front());
    inventories[1] = std::move(output.front());
    next_item      = next;
    return machine_run::done;
}

auto valid_crafting_machine(const structure_layout& layout, const crafting_machine_state& state) -> bool {
    const auto part = std::ranges::find(layout.parts, state.part, &structure_part::id);
    if (part == layout.parts.end())
        return false;
    const auto* p_machine = find_module<crafting_machine_module>(part_definition(part->kind));
    return p_machine && p_machine->environment.index == recipe_definition_of(state.recipe).environment.index;
}
