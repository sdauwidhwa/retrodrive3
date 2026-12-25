#include "ui/menu_screen.hpp"
#include "input/controls.hpp"
#include "ui/dom_widgets.hpp"
#include "ui/floating_window.hpp"
#include <fmt/format.h>

namespace {
constexpr float k_nav_width{280};
constexpr float k_menu_layer{floating_window::k_above_stack + 100};

// In game the world shows through the menu: dimmed where no page is shown, faintly behind a page.
constexpr auto      translucent(glm::vec4 color, float alpha) -> glm::vec4 { return {color.r, color.g, color.b, alpha}; }
constexpr glm::vec4 k_in_game_backdrop{0, 0, 0, 0.35f};
constexpr float     k_in_game_panel_alpha{0.85f};
}

auto menu_screen::show(page value, const context& context) -> void {
    m_page = value;
    notice.clear();
    switch (value) {
    case page::new_world:
        worlds.show(world_menu_page::page::create, context.saves);
        break;
    case page::load_world:
        worlds.show(world_menu_page::page::load, context.saves);
        break;
    case page::multiplayer:
        multiplayer.show(context.config);
        break;
    case page::game_data_editor:
        data_editor.show();
        break;
    case page::none:
    case page::settings:
        break;
    }
    m_wz_nav_stale = true;
}

auto menu_screen::mode() const -> nav_mode {
    if (m_page == page::settings)
        return nav_mode::settings;
    if (m_page == page::game_data_editor && data_editor.wz_patches_open())
        return nav_mode::hidden;
    return nav_mode::entries;
}

auto menu_screen::prepare(dom_tree& tree, handle_dom_node parent, glm::vec2 extent, const context& context, dom_interaction_state& interaction) -> void {
    if (m_p_tree != &tree)
        hide(interaction);
    m_p_tree = &tree;
    if (!tree.get(m_root)) {
        interaction.reset(tree);
        m_root                  = tree.create_box({.position = glm::vec2{}, .width_mode = dom_size_mode::fixed, .height_mode = dom_size_mode::fixed, .stack_direction = dom_stack_direction::row, .background_color = ui_theme::k_background, .depth_offset = k_menu_layer}, parent);
        tree.get(m_root)->scope = static_cast<int>(input::scope_id::window);
        m_nav                   = tree.create_box({.width_mode = dom_size_mode::fixed, .width = k_nav_width, .gap = ui_theme::k_gap, .flex_shrink = 0, .background_color = ui_theme::k_inset}, m_root);
        m_content               = tree.create_box({.flex_grow = 1, .background_color = ui_theme::k_panel}, m_root);
        m_wz_nav_stale          = true;
    }
    auto& root                                  = tree.get(m_root)->style;
    root.width                                  = extent.x;
    root.height                                 = extent.y;
    const bool wz_in_game                       = context.game.has_value();
    root.background_color                       = wz_in_game ? k_in_game_backdrop : ui_theme::k_background;
    tree.get(m_nav)->style.background_color     = wz_in_game ? translucent(ui_theme::k_inset, k_in_game_panel_alpha) : ui_theme::k_inset;
    tree.get(m_content)->style.background_color = !wz_in_game ? ui_theme::k_panel : m_page == page::none ? glm::vec4{}
                                                                                                         : translucent(ui_theme::k_panel, k_in_game_panel_alpha);
    if (m_built_page != m_page) {
        hide_page(m_built_page, interaction);
        m_built_page   = m_page;
        m_wz_nav_stale = true;
    }
    if (mode() != m_built_mode || context.game.has_value() != m_wz_built_in_game)
        m_wz_nav_stale = true;
    if (std::exchange(m_wz_nav_stale, false))
        fill_nav(context);
    if (auto* p_notice = tree.get(m_notice))
        p_notice->text = to_u32string(notice);
    switch (m_page) {
    case page::new_world:
    case page::load_world:
        worlds.prepare(tree, m_content, *context.p_atlas, interaction);
        break;
    case page::multiplayer:
        multiplayer.prepare(tree, m_content, *context.p_atlas, interaction);
        break;
    case page::game_data_editor:
        data_editor.prepare(tree, m_content, *context.p_atlas, interaction);
        if (data_editor.take_leave())
            show(page::none, context);
        break;
    case page::settings:
        settings.prepare(tree, m_nav, m_content, *context.p_keymap, *context.p_graphics_settings, *context.p_controls, *context.p_atlas, interaction);
        break;
    case page::none:
        break;
    }
}

// Clearing the navigation also removes Settings' sections, which Settings then builds again.
auto menu_screen::fill_nav(const context& context) -> void {
    auto& tree = *m_p_tree;
    dom_clear_children(tree, m_nav);
    m_notice             = {};
    m_built_mode         = mode();
    m_wz_built_in_game   = context.game.has_value();
    const bool wz_hidden = m_built_mode == nav_mode::hidden;
    auto&      nav       = tree.get(m_nav)->style;
    nav.width            = wz_hidden ? 0 : k_nav_width;
    nav.padding_left = nav.padding_right = nav.padding_top = nav.padding_bottom = wz_hidden ? 0 : ui_theme::k_padding;
    if (wz_hidden)
        return;
    const auto entry = [&](std::u32string label, bool wz_selected, std::function<void()> on_click, bool wz_enabled = true) {
        dom_button(tree, m_nav, {.label = std::move(label), .on_click = std::move(on_click), .wz_selected = wz_selected, .wz_enabled = wz_enabled});
    };
    if (m_built_mode == nav_mode::settings) {
        entry(U"Back", false, [this] {
            m_page         = page::none;
            m_wz_nav_stale = true;
        });
        return;
    }
    tree.create_text(U"RetroDrive", {.glyph_height = 2 * ui_theme::k_glyph_height}, {}, m_nav);
    const auto choose         = [this, context](page value) { return [this, context, value] { show(value, context); }; };
    const auto ask            = [this](request value) { return [this, value] { m_request = value; }; };
    const auto settings_label = to_u32string(fmt::format("Settings ({})", context.p_controls->keys_text(input::act::app_settings)));
    if (context.game) {
        entry(to_u32string(fmt::format("Resume ({})", context.p_controls->keys_text(input::act::app_menu))), false, [this] { open = false; });
        if (context.game->wz_savable)
            entry(U"Save", false, ask(request::save));
        entry(settings_label, false, choose(page::settings));
        entry(U"Main menu", false, ask(request::leave));
        entry(U"Quit", false, ask(request::quit));
        tree.create_box({.height_mode = dom_size_mode::fixed, .height = ui_theme::k_gap}, m_nav);
        entry(context.game->wz_pausable ? (wz_pause_while_open ? U"Pause while open: on" : U"Pause while open: off") : U"Pause: only local worlds", wz_pause_while_open && context.game->wz_pausable, [this] {
                  wz_pause_while_open = !wz_pause_while_open;
                  m_wz_nav_stale     = true; }, context.game->wz_pausable);
    } else {
        entry(U"New World", m_page == page::new_world, choose(page::new_world));
        entry(U"Load World", m_page == page::load_world, choose(page::load_world));
        entry(U"Multiplayer", m_page == page::multiplayer, choose(page::multiplayer));
        entry(U"Game Data Editor", m_page == page::game_data_editor, choose(page::game_data_editor));
        entry(settings_label, false, choose(page::settings));
        entry(U"Quit", false, ask(request::quit));
    }
    m_notice = tree.create_text(U"", {.color = ui_theme::k_text_muted, .warn_fractional_glyphs = true}, {}, m_nav);
}

auto menu_screen::hide_page(page value, dom_interaction_state& interaction) -> void {
    switch (value) {
    case page::new_world:
    case page::load_world:
        worlds.hide(interaction);
        break;
    case page::multiplayer:
        multiplayer.hide(interaction);
        break;
    case page::game_data_editor:
        data_editor.hide(interaction);
        break;
    case page::settings:
        settings.hide(interaction);
        break;
    case page::none:
        break;
    }
}

auto menu_screen::hide(dom_interaction_state& interaction) -> void {
    hide_page(m_built_page, interaction);
    m_built_page = page::none;
    // Handles are only unique within one tree; a kept handle could name a node of the next tree.
    if (m_p_tree && m_p_tree->get(m_root)) {
        interaction.reset(*m_p_tree);
        m_p_tree->destroy(m_root);
    }
    m_root = m_nav = m_content = m_notice = {};
}

auto menu_screen::back(bool wz_in_game) -> void {
    if (m_page == page::settings && settings.dismiss())
        return;
    if (wz_in_game) {
        open = false;
        return;
    }
    m_page         = page::none;
    m_wz_nav_stale = true;
}

auto menu_screen::instance() const -> std::uint64_t {
    return m_p_tree && m_p_tree->get(m_root) ? dom_instance(*m_p_tree, m_root) : 0;
}

auto menu_screen::wz_close_fired(const input::controls& input) const -> bool {
    const auto id = instance();
    return id && input.fired_in(input::act::window_close, id);
}
