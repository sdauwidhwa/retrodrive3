#include "gameplay/character_walker.hpp"

auto held_stack(const std::vector<inventory_instance>& inventories, character_walker_id id, const std::optional<held_item>& held) -> const item_stack* {
    if (!held)
        return nullptr;
    for (const auto& quick : quick_items(inventory_definitions_of(container_kind::character_walker), inventories, {container_kind::character_walker, id}))
        if (quick.inventory == held->inventory && quick.p_stack->kind == held->kind)
            return quick.p_stack;
    return nullptr;
}

auto wz_hands_busy(const std::vector<inventory_instance>& inventories) -> bool {
    return std::ranges::any_of(inventories, [](const inventory_instance& inventory) {
        return std::ranges::any_of(inventory.content, [](const item_stack& stack) { return item_definition_of(stack.kind).category == item_category::bulky; });
    });
}

auto wz_bare_hands(const std::vector<inventory_instance>& inventories, character_walker_id id, const std::optional<held_item>& main_hand) -> bool {
    return !wz_hands_busy(inventories) && !held_stack(inventories, id, main_hand);
}

auto wz_grip_allows(item_grip grip, hand_side hand) -> bool {
    switch (grip) {
    case item_grip::one_hand:
        return true;
    case item_grip::off_hand:
        return hand == hand_side::off;
    default:
        return hand == hand_side::main;
    }
}
