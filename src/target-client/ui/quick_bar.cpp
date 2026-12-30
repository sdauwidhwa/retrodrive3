#include "ui/quick_bar.hpp"
#include "gameplay/inventory.hpp"
#include "ui/gameplay_tooltips.hpp"
#include "ui/ui_theme.hpp"
#include "utils/utf8.hpp"
#include <fmt/format.h>

auto quick_bar::prepare(dom_tree& tree, handle_dom_node parent, const character_walker_state* p_walker, glm::vec2 extent) -> void {
    if (!p_walker || !p_walker->inventories) {
        hide(tree);
        return;
    }
    const auto& inventories = *p_walker->inventories;
    auto        quick       = quick_items(inventory_definitions_of(container_kind::character_walker), inventories, {container_kind::character_walker, p_walker->id});
    if (quick.size() > 9)
        quick.resize(9);
    if (quick.empty()) {
        hide(tree);
        return;
    }
    const auto hand_of = [&](const quick_item& item) -> std::string_view {
        const held_item here{item.inventory, item.p_stack->kind};
        const bool      wz_main = p_walker->held_main_hand == here && held_stack(inventories, p_walker->id, here) == item.p_stack;
        const bool      wz_off  = p_walker->held_off_hand == here && held_stack(inventories, p_walker->id, here) == item.p_stack;
        if (wz_main && (wz_off || find_module<holdable_module>(item_definition_of(item.p_stack->kind))->grip == item_grip::two_hands))
            return "both hands";
        return wz_main ? "main hand" : wz_off ? "off hand"
                                              : "";
    };
    std::string shown;
    for (const auto& item : quick)
        shown += fmt::format("{}\t{}\t{}\n", item.p_stack->kind.value, item.p_stack->count, hand_of(item));
    if (!tree.get(m_root) || shown != m_shown) {
        hide(tree);
        m_root = tree.create_box({.position = glm::vec2{}, .stack_direction = dom_stack_direction::row, .gap = 4, .wz_pointer_transparent = true}, parent);
        for (size_t i = 0; i < quick.size(); ++i) {
            const auto& stack      = *quick[i].p_stack;
            const auto& definition = item_definition_of(stack.kind);
            const auto  hand       = hand_of(quick[i]);
            const auto  slot       = tree.create_box({.width_mode = dom_size_mode::fixed, .width = k_slot_width, .padding_left = 6, .padding_right = 6, .padding_top = 4, .padding_bottom = 4, .gap = 2, .background_color = hand.empty() ? ui_theme::k_overlay : ui_theme::k_selected}, m_root);
            const auto  top        = tree.create_box({.stack_direction = dom_stack_direction::row, .gap = 6}, slot);
            tree.create_text(to_u32string(fmt::format("{}", i + 1)), {.color = ui_theme::k_text_muted}, {.width_mode = dom_size_mode::fit, .flex_shrink = 0}, top);
            const auto icon_box = tree.create_box({.width_mode = dom_size_mode::fixed, .width = 10, .padding_top = (ui_theme::k_glyph_height - 10) / 2, .flex_shrink = 0}, top);
            tree.create_box({.width_mode = dom_size_mode::fixed, .width = 10, .height_mode = dom_size_mode::fixed, .height = 10, .background_color = category_color(definition.category)}, icon_box);
            if (!hand.empty())
                tree.create_text(to_u32string(hand), {.color = ui_theme::k_accent}, {.width_mode = dom_size_mode::fit, .flex_shrink = 0}, top);
            tree.create_text(to_u32string(stack.count > 1 ? fmt::format("{} × {}", definition.name, stack.count) : std::string{definition.name}), {}, {}, slot);
        }
        m_shown = std::move(shown);
    }
    auto& box          = *tree.get(m_root);
    box.style.position = glm::vec2{extent.x * 0.5f - box.computed_size.x * 0.5f, extent.y - k_margin - box.computed_size.y};
}

auto quick_bar::top_left(const dom_tree& tree) const -> std::optional<glm::vec2> {
    const auto* p_box = tree.get(m_root);
    return p_box && p_box->style.position ? p_box->style.position : std::nullopt;
}

auto quick_bar::hide(dom_tree& tree) -> void {
    if (tree.get(m_root))
        tree.destroy(m_root);
    m_root = {};
    m_shown.clear();
}
