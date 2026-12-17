#pragma once

#include "input/controls.hpp"
#include "ui/dom_scroll_view.hpp"

// The control settings: key bindings and their timing. Its sections join the settings window's
// sidebar, and it lays out two columns of its own: the commands of the selected section and the
// selected command. Edits go to a draft compiled on every change, so conflicts show at once and the
// draft can be tried in the detail column.
class control_settings_panel {
public:
    // Asks in the window's footer first: the question, the answer's label and the asking button.
    std::function<void(std::string text, std::u32string label, handle_dom_node source, std::function<void()> run)> ask;
    std::function<void()>                                                                                          on_draft_change;

    auto start(const input::keymap& applied) -> void;
    // While the window is shown, the draft runs as the controls' preview.
    auto show(dom_tree& tree, input::controls& controls) -> void;
    auto hide() -> void;
    // Adds the panel's sections; activate selects this panel in the window.
    auto fill_nav(handle_dom_node parent, bool wz_active, std::function<void()> activate) -> void;
    auto take_stale_nav() -> bool { return std::exchange(m_wz_stale_nav, false); }
    // Lays out the panel's columns in the area, and leaves it before the area is cleared.
    auto build(handle_dom_node area) -> void;
    auto leave() -> void;
    auto prepare() -> void;
    // Backs out of a picker. False when there is nothing to back out of.
    auto dismiss() -> bool;

    auto error_count() const -> std::ptrdiff_t;
    auto wz_changed() const -> bool { return m_draft != m_applied; }
    auto wz_default() const -> bool { return m_draft == input::keymap{}; }
    auto reset_all() -> void;
    auto revert() -> void;
    auto apply() -> void;
    // The draft, once applied.
    auto take_apply() -> std::optional<input::keymap> { return std::exchange(m_apply, std::nullopt); }

private:
    // Sections below zero; zero and up are scopes.
    static constexpr int k_all{-3}, k_timing{-2}, k_general{-1};

    // Where a captured chord or a picked reference goes: entries of an action with one role, or one
    // term of an axis.
    struct target {
        int                    action{}, term{-1};
        input::continuous_role role{};

        auto operator==(const target&) const -> bool = default;
    };

    auto add_nav(handle_dom_node parent, int section, std::string_view label, int depth) -> void;
    auto fill_list() -> void;
    auto fill_detail() -> void;
    auto add_entries(handle_dom_node parent, std::string_view title, std::string_view hint, target where) -> void;
    auto add_picker(handle_dom_node parent, target where) -> void;
    auto add_motions(handle_dom_node parent, int action) -> void;
    auto add_response(handle_dom_node parent, int action) -> void;
    auto add_test(handle_dom_node parent, int action) -> void;
    auto update_test() -> void;
    auto add_stepper(handle_dom_node parent, std::string_view label, float value, float step, float low, float high, std::string_view unit, std::function<void(float)> set) -> void;

    auto wz_in_section(int action) const -> bool;
    auto summary(int action) const -> std::string;
    auto entry_text(const input::binding::entry& entry) const -> std::string;
    auto referenced_keys(int action, int depth) const -> std::string;
    auto binding_of(const input::keymap& settings, int action) const -> const input::binding&;
    auto binding_of(int action) const -> const input::binding& { return binding_of(m_draft, action); }
    auto edit(int action, std::function<void(input::binding&)> change) -> void;
    auto add_entry(target where, input::binding::entry entry) -> void;
    auto changed() -> void;
    auto select(int action) -> void;

    dom_tree*                    m_p_tree{};
    input::controls*             m_p_controls{};
    dom_scroll_view              m_list, m_detail;
    input::keymap                m_draft, m_applied;
    input::keymap_compiled       m_compiled;
    std::optional<input::keymap> m_apply;
    std::optional<target>        m_capture, m_picker;
    std::function<void()>        m_activate;
    bool                         m_wz_shown{}, m_wz_active{}, m_wz_motion_picker{};
    int                          m_section{k_all}, m_action{-1}, m_fired{};
    std::vector<int>             m_v_collapsed;
    bool                         m_wz_stale_nav{}, m_wz_stale_list{}, m_wz_stale_detail{};
    handle_dom_node              m_test_text, m_test_marker;
};
