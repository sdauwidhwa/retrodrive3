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

// Clears the tree and starts it with a root that declares the tree's input scope.
auto dom_root(dom_tree& tree, int scope, dom_style style = {}) -> handle_dom_node;
