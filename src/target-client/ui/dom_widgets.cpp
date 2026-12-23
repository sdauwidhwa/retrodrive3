#include "ui/dom_widgets.hpp"
#include "utils/utf8.hpp"
#include <algorithm>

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
    p_button->style.background_color = state.wz_hidden ? glm::vec4{} : state.wz_selected ? (state.wz_enabled ? ui_theme::k_selected : ui_theme::k_selected_disabled)
                                                                   : state.wz_enabled    ? ui_theme::k_button
                                                                                         : ui_theme::k_button_disabled;
    p_button->style.highlight_color  = wz_live ? ui_theme::highlight_of(state.wz_selected) : glm::vec4{};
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

auto dom_fit() -> dom_style { return {.width_mode = dom_size_mode::fit, .flex_shrink = 0}; }

auto dom_caption(dom_tree& tree, handle_dom_node parent, std::string_view value, glm::vec4 color, float width) -> handle_dom_node {
    const auto box = tree.create_box({.width_mode = width > 0 ? dom_size_mode::fixed : dom_size_mode::auto_size, .width = width, .padding_top = ui_theme::k_button_padding_y, .flex_grow = width > 0 ? 0.0f : 1.0f, .flex_shrink = width > 0 ? 0.0f : 1.0f}, parent);
    return tree.create_text(to_u32string(value), {.color = color, .warn_fractional_glyphs = true}, {}, box);
}

auto dom_list_item(dom_tree& tree, handle_dom_node parent, std::string_view label, std::string_view detail, bool wz_selected, std::string_view key, std::function<void()> on_click, glm::vec4 detail_color, float indent) -> handle_dom_node {
    const auto item          = tree.create_box({.padding_left     = ui_theme::k_button_padding_x + indent,
                                                .padding_right    = ui_theme::k_button_padding_x,
                                                .padding_top      = ui_theme::k_button_padding_y,
                                                .padding_bottom   = ui_theme::k_button_padding_y,
                                                .stack_direction  = dom_stack_direction::row,
                                                .gap              = ui_theme::k_gap,
                                                .background_color = wz_selected ? ui_theme::k_selected : glm::vec4{},
                                                .highlight_color  = ui_theme::highlight_of(wz_selected),
                                                .wz_focusable     = true},
                                               parent);
    tree.get(item)->on_click = std::move(on_click);
    tree.get(item)->key      = dom_key(key);
    tree.create_text(to_u32string(label), {.warn_fractional_glyphs = true}, {.flex_grow = 1}, item);
    tree.create_text(to_u32string(detail), {.color = detail_color, .warn_fractional_glyphs = true}, {.width_mode = dom_size_mode::fit}, item);
    return item;
}

auto dom_leading_slot(dom_tree& tree, handle_dom_node item, float width) -> handle_dom_node {
    const auto slot     = tree.create_box({.width_mode = dom_size_mode::fixed, .width = width, .flex_shrink = 0}, item);
    auto&      children = tree.get(item)->v_children;
    std::rotate(children.begin(), children.end() - 1, children.end());
    return slot;
}

auto dom_fold_arrow(dom_tree& tree, handle_dom_node slot, bool wz_open, std::function<void()> on_toggle) -> void {
    tree.create_text(std::u32string{wz_open ? ui_theme::k_fold_open : ui_theme::k_fold_closed}, {.color = ui_theme::k_text_muted}, {}, slot);
    auto& node                 = *tree.get(slot);
    node.style.highlight_color = ui_theme::k_hover;
    node.style.wz_focusable    = true;
    node.on_click              = std::move(on_toggle);
}

auto dom_clear_children(dom_tree& tree, handle_dom_node node) -> void {
    if (auto* p_node = tree.get(node))
        while (!p_node->v_children.empty())
            tree.destroy(p_node->v_children.back());
}

auto dom_root(dom_tree& tree, int scope, dom_style style) -> handle_dom_node {
    tree.clear();
    tree.set_root(tree.create_box(style));
    tree.get(tree.root())->scope = scope;
    return tree.root();
}
