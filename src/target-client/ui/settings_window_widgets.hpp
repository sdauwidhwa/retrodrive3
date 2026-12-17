#pragma once

#include "ui/dom_widgets.hpp"
#include "utils/utf8.hpp"
#include <algorithm>
#include <functional>

// Building blocks shared by the settings window and its panels.
namespace settings_window_widgets {
inline auto text(dom_tree& tree, handle_dom_node parent, std::string_view value, glm::vec4 color = ui_theme::k_text) -> handle_dom_node {
    return tree.create_text(to_u32string(value), {.color = color, .warn_fractional_glyphs = true}, {}, parent);
}

// Text lined up with the label of a button beside it. Zero width fills the row.
inline auto caption(dom_tree& tree, handle_dom_node parent, std::string_view value, glm::vec4 color, float width = 0) -> handle_dom_node {
    const auto box = tree.create_box({.width_mode = width > 0 ? dom_size_mode::fixed : dom_size_mode::auto_size, .width = width, .padding_top = ui_theme::k_button_padding_y, .flex_grow = width > 0 ? 0.0f : 1.0f, .flex_shrink = width > 0 ? 0.0f : 1.0f}, parent);
    return text(tree, box, value, color);
}

inline auto heading(dom_tree& tree, handle_dom_node parent, std::string_view value) -> void {
    text(tree, tree.create_box({.padding_top = ui_theme::k_gap}, parent), value, ui_theme::k_accent);
}

inline auto fit() -> dom_style { return {.width_mode = dom_size_mode::fit, .flex_shrink = 0}; }

inline auto keyed(dom_tree& tree, handle_dom_node node, std::string_view name) -> handle_dom_node {
    tree.get(node)->key = dom_key(name);
    return node;
}

inline auto clear(dom_tree& tree, handle_dom_node node) -> void {
    if (auto* p_node = tree.get(node))
        while (!p_node->v_children.empty())
            tree.destroy(p_node->v_children.back());
}

// A row that selects something: a label, and muted detail at its right.
inline auto list_item(dom_tree& tree, handle_dom_node parent, std::string_view label, std::string_view detail, glm::vec4 color, bool wz_selected, std::string_view key, std::function<void()> on_click) -> handle_dom_node {
    const auto item          = tree.create_box({.padding_left     = ui_theme::k_button_padding_x,
                                                .padding_right    = ui_theme::k_button_padding_x,
                                                .padding_top      = ui_theme::k_button_padding_y,
                                                .padding_bottom   = ui_theme::k_button_padding_y,
                                                .stack_direction  = dom_stack_direction::row,
                                                .gap              = ui_theme::k_gap,
                                                .background_color = wz_selected ? ui_theme::k_selected : glm::vec4{},
                                                .highlight_color  = ui_theme::k_hover,
                                                .wz_focusable     = true},
                                               parent);
    tree.get(item)->on_click = std::move(on_click);
    keyed(tree, item, key);
    tree.create_text(to_u32string(label), {.color = color, .warn_fractional_glyphs = true}, {.flex_grow = 1}, item);
    if (!detail.empty())
        tree.create_text(to_u32string(detail), {.color = ui_theme::k_text_muted, .warn_fractional_glyphs = true}, {.width_mode = dom_size_mode::fit}, item);
    return item;
}

// A fixed slot before the label, so rows with and without a mark line up.
inline auto leading_slot(dom_tree& tree, handle_dom_node item, float width) -> handle_dom_node {
    const auto slot     = tree.create_box({.width_mode = dom_size_mode::fixed, .width = width, .flex_shrink = 0}, item);
    auto&      children = tree.get(item)->v_children;
    std::rotate(children.begin(), children.end() - 1, children.end());
    return slot;
}
}
