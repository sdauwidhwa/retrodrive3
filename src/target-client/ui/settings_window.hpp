#pragma once

#include "graphics/display_settings.hpp"
#include "input/controls.hpp"
#include "ui/dom_interaction.hpp"
#include "ui/dom_scroll_view.hpp"
#include "ui/dom_slider.hpp"
#include "ui/floating_window.hpp"

// Three columns: a section tree, the items of the selected section (commands or display settings)
// and the selected item. Edits go to drafts; the keymap draft is compiled on every change, so
// conflicts show at once and it can be tried in the detail column. Nothing reaches the game until
// Apply; the drafts survive closing.
class settings_window {
public:
    bool open{};

    auto prepare(dom_tree& tree, handle_dom_node parent, const input::keymap& applied, const graphics::display_settings& applied_display, input::controls& controls, const graphics::unifont_atlas& atlas, glm::vec2 extent, dom_interaction_state& interaction) -> void;
    auto hide(dom_interaction_state& interaction) -> void;
    auto window() const -> const floating_window& { return m_window; }
    // The draft, once Apply is clicked.
    auto take_apply() -> std::optional<input::keymap> { return std::exchange(m_apply, std::nullopt); }
    auto take_apply_display() -> std::optional<graphics::display_settings> { return std::exchange(m_apply_display, std::nullopt); }
    // Backs out of a question or a picker. False when there is nothing to back out of.
    auto dismiss() -> bool;

private:
    // Sections below zero; zero and up are scopes.
    static constexpr int k_display{-4}, k_all{-3}, k_timing{-2}, k_general{-1};

    enum class display_item {
        frame_rate_limit,
        vsync,
    };

    // Where a captured chord or a picked reference goes: entries of an action with one role, or one
    // term of an axis.
    struct target {
        int                    action{}, term{-1};
        input::continuous_role role{};

        auto operator==(const target&) const -> bool = default;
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
    auto add_nav(handle_dom_node parent, int section, std::string_view label, int depth) -> void;
    auto fill_list() -> void;
    auto fill_detail() -> void;
    auto add_entries(handle_dom_node parent, std::string_view title, std::string_view hint, target where) -> void;
    auto add_picker(handle_dom_node parent, target where) -> void;
    auto add_motions(handle_dom_node parent, int action) -> void;
    auto add_response(handle_dom_node parent, int action) -> void;
    auto add_test(handle_dom_node parent, int action) -> void;
    auto update_test() -> void;
    auto fill_display_list() -> void;
    auto fill_display_detail() -> void;
    auto update_display() -> void;
    auto display_changed() -> void;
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
    auto ask(std::string text, std::u32string label, handle_dom_node source, std::function<void()> run) -> void;
    auto select(int action) -> void;

    dom_tree*                                 m_p_tree{};
    input::controls*                          m_p_controls{};
    floating_window                           m_window;
    dom_scroll_view                           m_nav, m_list, m_detail;
    input::keymap                             m_draft, m_applied;
    input::keymap_compiled                    m_compiled;
    std::optional<input::keymap>              m_apply;
    graphics::display_settings                m_display_draft, m_display_applied;
    std::optional<graphics::display_settings> m_apply_display;
    display_item                              m_display_item{};
    dom_slider                                m_frame_rate_slider;
    const graphics::unifont_atlas*            m_p_atlas{};
    std::optional<target>                     m_capture, m_picker;
    std::optional<question>                   m_question;
    std::optional<handle_dom_node>            m_focus; // Applied in prepare, where the interaction state is at hand.
    bool                                      m_wz_started{}, m_wz_motion_picker{};
    int                                       m_section{k_all}, m_action{-1}, m_fired{};
    std::vector<int>                          m_v_collapsed;
    bool                                      m_wz_stale_nav{}, m_wz_stale_list{}, m_wz_stale_detail{};
    handle_dom_node                           m_status, m_reset_all, m_revert, m_apply_button, m_test_text, m_test_marker, m_display_toggle;
};
