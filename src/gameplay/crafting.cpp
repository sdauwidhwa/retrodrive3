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

auto recipe_need_of(const recipe_stack& input, double scale) -> recipe_need {
    return input.contains ? recipe_need{.mass = input.contains->mass * scale} : recipe_need{.count = construction_count(input.count, scale)};
}

auto take_recipe_input(std::vector<inventory_instance>& inventories, const recipe_stack& input, recipe_need& need, std::vector<item_stack>& taken) -> void {
    const auto kind = recipe_stack_item(input);
    if (input.contains)
        need.mass -= inventory_take_component(inventories, kind, input.contains->component.index, need.mass, taken);
    else
        need.count -= inventory_take(inventories, kind, need.count, &taken);
}

auto blended_material(std::span<const item_stack> taken, material_use use) -> item_material {
    item_material  out;
    mixture_masses metals, raw;
    double         raw_mass{}, component_items_mass{}, power{}, durability{}, lightness{};
    const auto     weigh = [&](const item_qualities& qualities, double mass) {
        power      += qualities.power * mass;
        durability += qualities.durability * mass;
        lightness  += qualities.lightness * mass;
    };
    for (const auto& stack : taken) {
        const auto composition = item_composition(stack);
        const auto mass        = item_mass(stack);
        add_masses(metals, composition, mass, true);
        if (item_definition_of(stack.kind).use == material_use::none)
            add_masses(raw, composition, mass, true);
        else {
            component_items_mass += mass;
            weigh(stack.traits.material.qualities, mass);
        }
    }
    for (const auto& [component, mass] : raw)
        raw_mass += mass;
    out.composition = composition_of(metals, k_mixture_product_step);
    if (use == material_use::none)
        return out;
    if (const auto alloy = alloy_of(composition_of(raw, k_mixture_product_step)))
        weigh(qualities_for(alloy->properties, use), raw_mass);
    else
        raw_mass = 0;
    if (const auto total = raw_mass + component_items_mass; total > 0) {
        const auto mean = [&](double sum) { return static_cast<uint8_t>(std::lround(sum / total)); };
        out.qualities   = {mean(power), mean(durability), mean(lightness)};
    }
    return out;
}

auto recipe_makes(const recipe_definition& recipe, std::span<const item_stack> taken) -> std::vector<item_stack> {
    std::vector<item_stack> v_made;
    for (const auto& output : recipe.outputs) {
        if (output.part && !game_content().part_items.at(output.part->index.value))
            continue;
        auto        made       = new_item_stack(recipe_stack_item(output), output.count);
        const auto& definition = item_definition_of(made.kind);
        if (definition.use != material_use::none || !definition.composition.empty()) {
            made.traits.material = blended_material(taken, definition.use);
            // Made of just what its record says, it stacks with those that say nothing.
            if (made.traits.material.composition == composition_of(definition.composition))
                made.traits.material.composition.clear();
        }
        v_made.push_back(std::move(made));
    }
    if (!recipe.slag)
        return v_made;
    mixture_masses masses, held;
    for (const auto& stack : taken)
        add_masses(masses, item_composition(stack), item_mass(stack), false);
    for (const auto& stack : v_made)
        add_masses(held, item_composition(stack), item_mass(stack), true);
    double stone{}, metal{};
    for (const auto& [component, mass] : masses) {
        const auto family  = mixture_component_of(component).family;
        stone             += family == mixture_family::slag ? mass : 0;
        metal             += family == mixture_family::metal ? mass : 0;
    }
    for (const auto& [component, mass] : held)
        metal -= mass;
    for (const auto& [kind, mass] : {
             std::pair{recipe.slag->rocky.index, stone},
             std::pair{recipe.slag->metal.index, metal}
    })
        if (const auto count = std::floor(mass / item_definition_of(kind).mass + k_component_mass_tolerance); count >= 1)
            v_made.push_back(new_item_stack(kind, static_cast<uint32_t>(count)));
    return v_made;
}

auto run_machine_recipe(const recipe_definition& recipe, part_kind machine, std::vector<inventory_instance>& inventories, item_id& next_item) -> machine_run {
    std::vector<inventory_instance> staging{inventories.at(0)}, output{inventories.at(1)};
    std::vector<item_stack>         taken;
    for (const auto& input : recipe.inputs) {
        auto need = recipe_need_of(input);
        take_recipe_input(staging, input, need, taken);
        if (!need.met())
            return machine_run::missing_inputs;
    }
    const auto owners = part_inventory_definitions(machine).subspan(1, 1);
    auto       next   = next_item;
    for (const auto& made : recipe_makes(recipe, taken)) {
        const bool wz_contains = wz_container(made.kind);
        for (uint32_t i = 0; i < (wz_contains ? made.count : 1); ++i) {
            if (!next)
                throw std::overflow_error("item identities exhausted");
            auto stack = made;
            if (wz_contains) {
                stack.count = 1;
                stack.id    = next++;
            }
            if (!inventory_deliver(owners, output, stack))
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
