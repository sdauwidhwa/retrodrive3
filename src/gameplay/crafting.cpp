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
