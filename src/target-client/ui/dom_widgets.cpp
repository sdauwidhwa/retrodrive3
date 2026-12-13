#include "ui/dom_widgets.hpp"

auto dom_button(dom_tree& tree, handle_dom_node parent, dom_button_state state, dom_style style) -> handle_dom_node {
    if (style.padding_left == 0 && style.padding_right == 0 && style.padding_top == 0 && style.padding_bottom == 0) {
        style.padding_left = style.padding_right = ui_theme::k_button_padding_x;
        style.padding_top = style.padding_bottom = ui_theme::k_button_padding_y;
    }
    const auto button = tree.create_box(style, parent);
    tree.create_text({}, {.warn_fractional_glyphs = true}, {}, button);
    dom_button_set(tree, button, std::move(state));
    return button;
}

auto dom_button_set(dom_tree& tree, handle_dom_node button, dom_button_state state) -> void {
    dom_node* p_button = tree.get(button);
    if (!p_button || p_button->v_children.empty())
        return;
    const bool wz_live               = state.wz_enabled && !state.wz_hidden;
    p_button->style.background_color = state.wz_hidden ? glm::vec4{} : !state.wz_enabled ? ui_theme::k_button_disabled
                                                                   : state.wz_selected   ? ui_theme::k_selected
                                                                                         : ui_theme::k_button;
    p_button->style.highlight_color  = wz_live ? ui_theme::k_hover : glm::vec4{};
    p_button->style.wz_focusable     = wz_live;
    p_button->on_click               = wz_live ? std::move(state.on_click) : std::function<void()>{};
    p_button->action                 = wz_live ? state.action : -1;
    if (dom_node* p_text = tree.get(p_button->v_children.front())) {
        p_text->text             = state.wz_hidden ? std::u32string{} : std::move(state.label);
        p_text->text_style.color = state.wz_enabled ? ui_theme::k_text : ui_theme::k_text_muted;
    }
}

auto dom_panel(dom_tree& tree, handle_dom_node parent, dom_style style) -> handle_dom_node {
    style.padding_left = style.padding_right = style.padding_top = style.padding_bottom = ui_theme::k_padding;
    style.gap                                                                           = ui_theme::k_gap;
    return tree.create_box(style, parent);
}

auto dom_row(dom_tree& tree, handle_dom_node parent, dom_style style) -> handle_dom_node {
    style.stack_direction = dom_stack_direction::row;
    style.gap             = ui_theme::k_gap;
    return tree.create_box(style, parent);
}

auto dom_root(dom_tree& tree, int scope, dom_style style) -> handle_dom_node {
    tree.clear();
    tree.set_root(tree.create_box(style));
    tree.get(tree.root())->scope = scope;
    return tree.root();
}
