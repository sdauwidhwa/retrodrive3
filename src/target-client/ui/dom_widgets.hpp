#pragma once

#include "ui/dom_node.hpp"
#include "ui/ui_theme.hpp"

// A button is a box with one text child. Its look follows its state; hover and focus highlight it.
struct dom_button_state {
    std::u32string        label;
    std::function<void()> on_click;
    int                   action{-1}; // Clicking triggers the action; holding its keys shows it pressed.
    bool                  wz_selected{}, wz_enabled{true}, wz_hidden{};
};

// Layout comes from `style`; zero padding gets the standard button padding.
auto dom_button(dom_tree& tree, handle_dom_node parent, dom_button_state state, dom_style style = {}) -> handle_dom_node;
auto dom_button_set(dom_tree& tree, handle_dom_node button, dom_button_state state) -> void;

// A column with the standard padding and gap, for window content and panels.
auto dom_panel(dom_tree& tree, handle_dom_node parent, dom_style style = {}) -> handle_dom_node;
// A row with the standard gap.
auto dom_row(dom_tree& tree, handle_dom_node parent, dom_style style = {}) -> handle_dom_node;

// Sizes a box to its content without shrinking it.
auto dom_fit() -> dom_style;
// Text lined up with the label of a button beside it. Zero width fills the row.
auto dom_caption(dom_tree& tree, handle_dom_node parent, std::string_view value, glm::vec4 color, float width = 0) -> handle_dom_node;
// A row that selects something: a label, and muted detail at its right.
auto dom_list_item(dom_tree& tree, handle_dom_node parent, std::string_view label, std::string_view detail, bool wz_selected, std::string_view key, std::function<void()> on_click, glm::vec4 detail_color = ui_theme::k_text_muted, float indent = 0) -> handle_dom_node;
// A fixed slot before the label of a list item, so items with and without a mark line up.
auto dom_leading_slot(dom_tree& tree, handle_dom_node item, float width) -> handle_dom_node;
// Fills an empty box with the fold mark; clicking it calls on_toggle.
auto dom_fold_arrow(dom_tree& tree, handle_dom_node slot, bool wz_open, std::function<void()> on_toggle) -> void;
auto dom_clear_children(dom_tree& tree, handle_dom_node node) -> void;

// Clears the tree and starts it with a root that declares the tree's input scope.
auto dom_root(dom_tree& tree, int scope, dom_style style = {}) -> handle_dom_node;
