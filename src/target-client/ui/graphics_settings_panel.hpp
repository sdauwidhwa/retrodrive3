#pragma once

#include "graphics/graphics_settings.hpp"
#include "ui/dom_scroll_view.hpp"
#include "ui/dom_slider.hpp"

// The graphics settings on one page beside the settings window's sidebar: each setting is a row
// with its control, explained below it. A setting whose draft differs from the applied one is
// accented.
class graphics_settings_panel {
public:
    std::function<void()>                             on_draft_change;
    std::function<bool(graphics::vertical_sync_mode)> wz_vertical_sync_mode_supported; // Unsupported modes are left out.

    auto start(const graphics::graphics_settings& applied) -> void;
    auto build(dom_tree& tree, handle_dom_node area, const graphics::unifont_atlas& atlas) -> void;
    // Shows the draft in the controls.
    auto prepare() -> void;

    auto wz_changed() const -> bool { return m_draft != m_applied; }
    auto wz_default() const -> bool { return m_draft == graphics::graphics_settings{}; }
    auto reset_all() -> void { m_draft = {}; }
    auto revert() -> void { m_draft = m_applied; }
    auto apply() -> void;
    // The draft, once applied.
    auto take_apply() -> std::optional<graphics::graphics_settings> { return std::exchange(m_apply, std::nullopt); }

private:
    auto add_setting(handle_dom_node parent, std::string_view label, std::string_view explanation) -> handle_dom_node;
    auto changed() -> void;

    dom_tree*                                                             m_p_tree{};
    dom_scroll_view                                                       m_page;
    dom_slider                                                            m_frame_rate_limit_slider;
    graphics::graphics_settings                                           m_draft, m_applied;
    std::optional<graphics::graphics_settings>                            m_apply;
    handle_dom_node                                                       m_display_label, m_frame_rate_limited_label, m_frame_rate_limited_button, m_frame_rate_limit_label, m_vertical_sync_label;
    std::vector<std::pair<graphics::display_mode, handle_dom_node>>       m_v_display_buttons;
    std::vector<std::pair<graphics::vertical_sync_mode, handle_dom_node>> m_v_vertical_sync_buttons;
};
