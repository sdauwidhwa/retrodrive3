#include "ui/graphics_settings_panel.hpp"
#include "ui/settings_window_widgets.hpp"
#include <fmt/format.h>

using namespace settings_window_widgets;

namespace {
constexpr float k_label_width{160};

auto vertical_sync_mode_label(graphics::vertical_sync_mode mode) -> std::u32string {
    switch (mode) {
    case graphics::vertical_sync_mode::mailbox:
        return U"Mailbox";
    case graphics::vertical_sync_mode::off:
        return U"Off";
    default:
        return U"On";
    }
}

auto display_mode_label(graphics::display_mode mode) -> std::u32string { return mode == graphics::display_mode::windowed_fullscreen ? U"Windowed fullscreen" : U"Windowed"; }
auto display_mode_key(graphics::display_mode mode) -> std::string { return mode == graphics::display_mode::windowed_fullscreen ? "graphics/display/windowed_fullscreen" : "graphics/display/windowed"; }

auto vertical_sync_mode_key(graphics::vertical_sync_mode mode) -> std::string {
    switch (mode) {
    case graphics::vertical_sync_mode::mailbox:
        return "graphics/vertical_sync/mailbox";
    case graphics::vertical_sync_mode::off:
        return "graphics/vertical_sync/off";
    default:
        return "graphics/vertical_sync/on";
    }
}
}

auto graphics_settings_panel::start(const graphics::graphics_settings& applied) -> void {
    m_draft = m_applied = applied;
}

// A row with the label and the setting's control, and its explanation below. Returns the row.
auto graphics_settings_panel::add_setting(handle_dom_node parent, std::string_view label, std::string_view explanation) -> handle_dom_node {
    auto&      tree    = *m_p_tree;
    const auto setting = tree.create_box({.gap = ui_theme::k_gap}, parent);
    const auto row     = dom_row(tree, setting);
    caption(tree, row, label, ui_theme::k_text, k_label_width);
    if (!explanation.empty())
        text(tree, setting, explanation, ui_theme::k_text_muted);
    return row;
}

auto graphics_settings_panel::build(dom_tree& tree, handle_dom_node area, const graphics::unifont_atlas& atlas) -> void {
    m_p_tree = &tree;
    m_page.create(tree, area, {.flex_grow = 1});
    const auto page     = m_page.content();
    auto&      style    = tree.get(page)->style;
    style.gap           = ui_theme::k_gap;
    style.padding_left  = ui_theme::k_gap;
    style.padding_right = ui_theme::k_gap;
    const auto label    = [&](handle_dom_node row) { return tree.get(row)->v_children.front(); };

    heading(tree, page, "Display");
    auto row        = add_setting(page, "Mode", "Windowed fullscreen covers the whole monitor the window is mostly on, without a border, at the desktop's resolution. Switching to another program leaves the game where it is, behind that program. Windowed goes back to the window's earlier place and size.");
    m_display_label = label(row);
    m_v_display_buttons.clear();
    for (const auto mode : graphics::k_display_modes)
        m_v_display_buttons.emplace_back(mode, keyed(tree, dom_button(tree, row, {}, fit()), display_mode_key(mode)));

    heading(tree, page, "Frame rate");
    row                   = add_setting(page, "VSync", "On shows each frame at the display's next refresh: no tearing, and no more frames than the refresh rate. Mailbox draws as many frames as it can and shows the newest at each refresh: no tearing and less delay, but the graphics card works harder. Off shows each frame as soon as it is ready: the least delay, with possible tearing. Modes the graphics card lacks are not offered.");
    m_vertical_sync_label = label(row);
    m_v_vertical_sync_buttons.clear();
    // A mode the device lacks stays while chosen, so the choice stays visible.
    for (const auto mode : graphics::k_vertical_sync_modes)
        if (mode == graphics::vertical_sync_mode::on || mode == m_draft.vertical_sync || !wz_vertical_sync_mode_supported || wz_vertical_sync_mode_supported(mode))
            m_v_vertical_sync_buttons.emplace_back(mode, keyed(tree, dom_button(tree, row, {}, fit()), vertical_sync_mode_key(mode)));
    row                         = add_setting(page, "Limit frame rate", "Draws at most the frames per second below, which saves power and keeps the graphics card cooler. With VSync on, the display's refresh rate limits it too.");
    m_frame_rate_limited_label  = label(row);
    m_frame_rate_limited_button = keyed(tree, dom_button(tree, row, {}, fit()), "graphics/frame_rate_limited");
    row                         = add_setting(page, "Frames per second", fmt::format("Drag, pick a recommended rate or type one from {:.0f} to {:.0f}. Kept while the limit is off.", graphics::k_frame_rate_limit_low, graphics::k_frame_rate_limit_high));
    m_frame_rate_limit_label    = label(row);
    auto& slider                = m_frame_rate_limit_slider;
    slider.range                = {graphics::k_frame_rate_limit_low, graphics::k_frame_rate_limit_high};
    slider.increment            = 1;
    slider.decimals             = 0;
    slider.recommended_values   = {30, 60, 120, 144, 240, 360};
    slider.on_change            = [this](float value) {
        m_draft.frame_rate_limit = value;
        changed();
    };
    slider.create(tree, row, atlas, {.flex_grow = 1});
}

auto graphics_settings_panel::prepare() -> void {
    if (!m_p_tree)
        return;
    auto&      tree          = *m_p_tree;
    const auto label_changed = [&](handle_dom_node box, bool wz_changed) {
        if (const dom_node* p_box = tree.get(box))
            if (dom_node* p_text = tree.get(p_box->v_children.front()))
                p_text->text_style.color = wz_changed ? ui_theme::k_accent : ui_theme::k_text;
    };
    const auto toggle = [&](handle_dom_node button, bool graphics::graphics_settings::* field) {
        dom_button_set(tree, button, {.label = m_draft.*field ? U"On" : U"Off", .on_click = [this, field] {
                                          m_draft.*field = !(m_draft.*field);
                                          changed();
                                      },
                                      .wz_selected = m_draft.*field});
    };
    toggle(m_frame_rate_limited_button, &graphics::graphics_settings::wz_frame_rate_limited);
    for (const auto& [mode, button] : m_v_display_buttons)
        dom_button_set(tree, button, {.label = display_mode_label(mode), .on_click = [this, mode] {
                                          m_draft.display = mode;
                                          changed();
                                      },
                                      .wz_selected = m_draft.display == mode});
    for (const auto& [mode, button] : m_v_vertical_sync_buttons)
        dom_button_set(tree, button, {.label = vertical_sync_mode_label(mode), .on_click = [this, mode] {
                                          m_draft.vertical_sync = mode;
                                          changed();
                                      },
                                      .wz_selected = m_draft.vertical_sync == mode});
    m_frame_rate_limit_slider.sync(m_draft.frame_rate_limit, !m_draft.wz_frame_rate_limited);
    label_changed(m_frame_rate_limited_label, m_draft.wz_frame_rate_limited != m_applied.wz_frame_rate_limited);
    label_changed(m_frame_rate_limit_label, m_draft.frame_rate_limit != m_applied.frame_rate_limit);
    label_changed(m_vertical_sync_label, m_draft.vertical_sync != m_applied.vertical_sync);
    label_changed(m_display_label, m_draft.display != m_applied.display);
}

auto graphics_settings_panel::apply() -> void {
    if (wz_changed())
        m_apply = m_applied = m_draft;
}

auto graphics_settings_panel::changed() -> void {
    if (on_draft_change)
        on_draft_change();
}
