#include "gameplay/crafting.hpp"
#include "gameplay/game_content.hpp"

auto recipe_definition_of(recipe_kind kind) -> const recipe_definition& { return game_content().recipes.at(kind.value); }

auto recipe_stack_item(const recipe_stack& stack) -> item_kind { return stack.item ? stack.item->index : *game_content().part_items.at(stack.part->index.value); }
