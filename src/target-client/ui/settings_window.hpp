#pragma once

#include "ui/control_settings_panel.hpp"
#include "ui/dom_interaction.hpp"
#include "ui/floating_window.hpp"
#include "ui/graphics_settings_panel.hpp"

// A sidebar of sections and a footer with Reset all, Revert and Apply around the selected settings
// panel, which lays out the rest in its own columns: the graphics panel one page, the control panel
// a list and a detail column. Edits go to each panel's draft. Nothing reaches the game until Apply,
// which applies every panel; the drafts survive closing.
class settings_window {
public:
    bool                                              open{};
    std::function<bool(graphics::vertical_sync_mode)> wz_vertical_sync_mode_supported; // Read when first prepared.

    auto prepare(dom_tree& tree, handle_dom_node parent, const input::keymap& applied_keymap, const graphics::graphics_settings& applied_graphics_settings, input::controls& controls, const graphics::unifont_atlas& atlas, glm::vec2 extent, dom_interaction_state& interaction) -> void;
    auto hide(dom_interaction_state& interaction) -> void;
    auto window() const -> const floating_window& { return m_window; }
    // A panel's draft, once Apply is clicked.
    auto take_applied_keymap() -> std::optional<input::keymap> { return m_control_settings_panel.take_apply(); }
    auto take_applied_graphics_settings() -> std::optional<graphics::graphics_settings> { return m_graphics_settings_panel.take_apply(); }
    // Backs out of a question or a picker. False when there is nothing to back out of.
    auto dismiss() -> bool;

private:
    enum class settings_panel_kind {
        graphics,
        control,
    };

    // A destructive button asks in the footer first.
    struct question {
        std::string           text;
        std::u32string        label;
        handle_dom_node       source; // Takes focus back afterwards.
        std::function<void()> run;
    };

    auto rebuild(handle_dom_node parent, glm::vec2 extent, dom_interaction_state& interaction) -> void;
    auto fill_nav() -> void;
    auto fill_panel_area() -> void;
    auto select_panel(settings_panel_kind kind) -> void;
    auto update_footer() -> void;
    auto ask(std::string text, std::u32string label, handle_dom_node source, std::function<void()> run) -> void;

    dom_tree*                      m_p_tree{};
    input::controls*               m_p_controls{};
    const graphics::unifont_atlas* m_p_atlas{};
    floating_window                m_window;
    dom_scroll_view                m_nav;
    graphics_settings_panel        m_graphics_settings_panel;
    control_settings_panel         m_control_settings_panel;
    settings_panel_kind            m_selected_panel{settings_panel_kind::graphics};
    std::optional<question>        m_question;
    std::optional<handle_dom_node> m_focus; // Applied in prepare, where the interaction state is at hand.
    bool                           m_wz_started{}, m_wz_stale_nav{}, m_wz_stale_panel_area{};
    handle_dom_node                m_panel_area, m_status, m_reset_all, m_revert, m_apply_button;
};
