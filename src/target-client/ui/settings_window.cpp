#include "ui/settings_window.hpp"
#include "ui/dom_widgets.hpp"
#include <cmath>
#include <fmt/format.h>

namespace {
using namespace input;

constexpr std::array k_once_gestures{gesture::press, gesture::tap, gesture::hold, gesture::release, gesture::repeat};
constexpr std::array k_role_gestures{gesture::press, gesture::tap, gesture::hold, gesture::release};
constexpr std::array k_gesture_labels{"On press", "On release", "On tap", "On hold", "Repeating"};

struct form {
    continuous_role  role;
    gesture          when;
    std::string_view label;
};
constexpr std::array k_term_forms{
    form{continuous_role::held,   gesture::press, "While held"   },
    form{continuous_role::toggle, gesture::press, "Toggle"       },
    form{continuous_role::toggle, gesture::tap,   "Toggle on tap"},
    form{continuous_role::start,  gesture::tap,   "Latch on tap" },
    form{continuous_role::end,    gesture::press, "Release latch"},
};

constexpr float k_nav_width{210}, k_list_width{300}, k_indent{14}, k_arrow_width{12}, k_mark_width{16};
constexpr float k_plot_width{240}, k_plot_height{120};
constexpr int   k_plot_bars{48};

auto text(dom_tree& tree, handle_dom_node parent, std::string_view value, glm::vec4 color = ui_theme::k_text) -> handle_dom_node {
    return tree.create_text(to_u32string(value), {.color = color, .warn_fractional_glyphs = true}, {}, parent);
}

// Text lined up with the label of a button beside it. Zero width fills the row.
auto caption(dom_tree& tree, handle_dom_node parent, std::string_view value, glm::vec4 color, float width = 0) -> handle_dom_node {
    const auto box = tree.create_box({.width_mode = width > 0 ? dom_size_mode::fixed : dom_size_mode::auto_size, .width = width, .padding_top = ui_theme::k_button_padding_y, .flex_grow = width > 0 ? 0.0f : 1.0f, .flex_shrink = width > 0 ? 0.0f : 1.0f}, parent);
    return text(tree, box, value, color);
}

auto heading(dom_tree& tree, handle_dom_node parent, std::string_view value) -> void {
    text(tree, tree.create_box({.padding_top = ui_theme::k_gap}, parent), value, ui_theme::k_accent);
}

auto fit() -> dom_style { return {.width_mode = dom_size_mode::fit, .flex_shrink = 0}; }

auto keyed(dom_tree& tree, handle_dom_node node, std::string_view name) -> handle_dom_node {
    tree.get(node)->key = dom_key(name);
    return node;
}

auto clear(dom_tree& tree, handle_dom_node node) -> void {
    if (auto* p_node = tree.get(node))
        while (!p_node->v_children.empty())
            tree.destroy(p_node->v_children.back());
}

// A row that selects something: a label, and muted detail at its right.
auto list_item(dom_tree& tree, handle_dom_node parent, std::string_view label, std::string_view detail, glm::vec4 color, bool wz_selected, std::string_view key, std::function<void()> on_click) -> handle_dom_node {
    const auto item          = tree.create_box({.padding_left     = ui_theme::k_button_padding_x,
                                                .padding_right    = ui_theme::k_button_padding_x,
                                                .padding_top      = ui_theme::k_button_padding_y,
                                                .padding_bottom   = ui_theme::k_button_padding_y,
                                                .stack_direction  = dom_stack_direction::row,
                                                .gap              = ui_theme::k_gap,
                                                .background_color = wz_selected ? ui_theme::k_selected : glm::vec4{},
                                                .highlight_color  = ui_theme::k_hover,
                                                .wz_focusable     = true},
                                               parent);
    tree.get(item)->on_click = std::move(on_click);
    keyed(tree, item, key);
    tree.create_text(to_u32string(label), {.color = color, .warn_fractional_glyphs = true}, {.flex_grow = 1}, item);
    if (!detail.empty())
        tree.create_text(to_u32string(detail), {.color = ui_theme::k_text_muted, .warn_fractional_glyphs = true}, {.width_mode = dom_size_mode::fit}, item);
    return item;
}

// A fixed slot before the label, so rows with and without a mark line up.
auto leading_slot(dom_tree& tree, handle_dom_node item, float width) -> handle_dom_node {
    const auto slot     = tree.create_box({.width_mode = dom_size_mode::fixed, .width = width, .flex_shrink = 0}, item);
    auto&      children = tree.get(item)->v_children;
    std::rotate(children.begin(), children.end() - 1, children.end());
    return slot;
}

auto kind_mark(action_kind kind) -> std::string_view {
    switch (kind) {
    case action_kind::once:
        return "•";
    case action_kind::continuous:
        return "~";
    case action_kind::axis:
        return "↔";
    }
    return "";
}

template <typename T, size_t N>
auto next_of(const std::array<T, N>& values, T current) -> T {
    const auto found = std::ranges::find(values, current);
    return found == values.end() || found + 1 == values.end() ? values.front() : *(found + 1);
}

auto entries_of(binding& value, int term) -> std::vector<binding::entry>& {
    return term < 0 ? value.entries : value.terms[static_cast<size_t>(term)].entries;
}

auto shaped(const binding::shape& shape, float input) -> float {
    if (input <= shape.dead_zone)
        return 0;
    return std::pow((input - shape.dead_zone) / (1 - shape.dead_zone), shape.exponent) * shape.sensitivity;
}

auto motion_label(motion source) -> std::string_view {
    switch (source) {
    case motion::mouse_x:
        return "Mouse left/right";
    case motion::mouse_y:
        return "Mouse up/down";
    case motion::wheel_x:
        return "Wheel sideways";
    case motion::wheel_y:
        return "Wheel";
    }
    return "?";
}

auto kind_text(action_kind kind) -> std::string_view {
    switch (kind) {
    case action_kind::once:
        return "Fires each time one of its bindings triggers.";
    case action_kind::continuous:
        return "Is on or off. Each section turns it on or off in its own way.";
    case action_kind::axis:
        return "A value from -1 to 1, from the keys of each direction plus mouse or wheel movement.";
    }
    return "";
}

auto scope_label(int scope) -> std::string_view {
    return scope < 0 ? "General" : std::string_view{game_schema().scopes[static_cast<size_t>(scope)].label};
}

auto frame_rate_text(const graphics::display_settings& settings) -> std::string {
    return settings.wz_frame_rate_limited ? fmt::format("{:.0f} fps", settings.frame_rate_limit) : "Off";
}
}

auto settings_window::prepare(dom_tree& tree, handle_dom_node parent, const input::keymap& applied, const graphics::display_settings& applied_display, input::controls& controls, const graphics::unifont_atlas& atlas, glm::vec2 extent, dom_interaction_state& interaction) -> void {
    if (m_p_tree != &tree)
        hide(interaction);
    m_p_tree     = &tree;
    m_p_controls = &controls;
    m_p_atlas    = &atlas;
    if (!std::exchange(m_wz_started, true)) {
        m_draft = m_applied = applied;
        m_display_draft = m_display_applied = applied_display;
        changed();
    }
    if (m_window.bounds.size == glm::vec2{}) {
        m_window.bounds = {
            {std::max(16.0f, (extent.x - 1000) / 2), 40            },
            {1000,           std::min(680.0f,        extent.y - 80)}
        };
        m_window.minimum = {760, 360};
    }
    if (!interaction.wz_dragging())
        m_window.cancel_drag();
    if (!tree.get(m_window.frame())) {
        rebuild(parent, extent, interaction);
        controls.set_preview(&m_compiled);
    }
    if (m_capture && !controls.wz_capturing()) {
        if (const auto keys = controls.take_capture()) {
            const bool wz_once = m_compiled.actions[m_capture->action].kind == action_kind::once;
            auto       role    = m_capture->role;
            // A wheel step cannot be held, so a state takes it as a toggle.
            if (!wz_once && role == continuous_role::held && keys->terminal.kind == source_kind::wheel)
                role = continuous_role::toggle;
            add_entry(*m_capture, {*keys, role, gesture::press});
        }
        m_capture.reset();
        m_wz_stale_detail = true;
    }
    if (std::exchange(m_wz_stale_nav, false))
        fill_nav();
    if (std::exchange(m_wz_stale_list, false))
        fill_list();
    if (std::exchange(m_wz_stale_detail, false))
        fill_detail();
    update_test();
    update_display();

    const auto errors             = std::ranges::count_if(m_compiled.issues, &issue::wz_error);
    const bool wz_keymap_changed  = m_draft != m_applied;
    const bool wz_display_changed = m_display_draft != m_display_applied;
    const bool wz_changed         = wz_keymap_changed || wz_display_changed;
    if (auto* p_status = tree.get(m_status)) {
        p_status->text             = to_u32string(m_question   ? m_question->text
                                                  : errors     ? fmt::format("{} problem{} to fix before applying: see the commands in red.", errors, errors == 1 ? "" : "s")
                                                  : wz_changed ? "Changes are not applied yet."
                                                               : "");
        p_status->text_style.color = errors && !m_question ? ui_theme::k_error : ui_theme::k_accent;
    }
    if (m_question) {
        // The answer takes Apply's place, away from the buttons that ask, so a double click cannot answer.
        dom_button_set(tree, m_reset_all, {.wz_hidden = true});
        dom_button_set(tree, m_revert, {.label = U"Cancel", .on_click = [this] { dismiss(); }});
        dom_button_set(tree, m_apply_button, {.label = m_question->label, .on_click = [this] {
                                                  const auto run = std::move(m_question->run);
                                                  m_focus        = m_question->source;
                                                  m_question.reset();
                                                  run();
                                              }});
    } else {
        const bool wz_display_section = m_section == k_display;
        dom_button_set(tree, m_reset_all, {.label = U"Reset all", .on_click = [this, wz_display_section] {
                                               if (wz_display_section)
                                                   ask("Reset every display setting to its default?", U"Reset all", m_reset_all, [this] { m_display_draft = {}; display_changed(); });
                                               else
                                                   ask("Reset every command to its default bindings?", U"Reset all", m_reset_all, [this] { m_draft = {}; changed(); });
                                           },
                                           .wz_enabled = wz_display_section ? m_display_draft != graphics::display_settings{} : m_draft != input::keymap{}});
        dom_button_set(tree, m_revert, {.label = U"Revert", .on_click = [this] {
                                            ask("Discard the changes not applied yet?", U"Discard", m_revert, [this] {
                                                m_draft         = m_applied;
                                                m_display_draft = m_display_applied;
                                                changed();
                                                display_changed();
                                            });
                                        },
                                        .wz_enabled = wz_changed});
        dom_button_set(tree, m_apply_button, {.label = U"Apply", .on_click = [this] {
                                                  if (m_draft != m_applied)
                                                      m_apply = m_applied = m_draft;
                                                  if (m_display_draft != m_display_applied)
                                                      m_apply_display = m_display_applied = m_display_draft;
                                                  m_wz_stale_list = true;
                                              },
                                              .wz_enabled = wz_changed && errors == 0});
    }
    if (m_focus)
        interaction.set_focus(tree, *std::exchange(m_focus, std::nullopt));
    m_window.layout(tree, extent);
}

auto settings_window::hide(dom_interaction_state& interaction) -> void {
    if (m_p_controls) {
        if (m_capture)
            m_p_controls->cancel_capture();
        m_p_controls->set_preview(nullptr);
    }
    m_capture.reset();
    m_question.reset();
    m_focus.reset();
    if (!m_p_tree || !m_p_tree->get(m_window.frame()))
        return;
    interaction.reset(*m_p_tree);
    m_p_tree->destroy(m_window.frame());
    m_window.cancel_drag();
}

auto settings_window::rebuild(handle_dom_node parent, glm::vec2 extent, dom_interaction_state& interaction) -> void {
    auto& tree = *m_p_tree;
    interaction.reset(tree);
    m_window.create(tree, parent, U"Settings", 200, {.on_close = [this] { open = false; }});
    tree.get(m_window.content())->scope = static_cast<int>(scope_id::settings);
    const auto panel                    = dom_panel(tree, m_window.content(), {.flex_grow = 1});
    const auto columns                  = dom_row(tree, panel, {.flex_grow = 1});
    m_nav.create(tree, columns, {.width_mode = dom_size_mode::fixed, .width = k_nav_width, .flex_shrink = 0, .background_color = ui_theme::k_inset});
    m_list.create(tree, columns, {.width_mode = dom_size_mode::fixed, .width = k_list_width, .flex_shrink = 0, .background_color = ui_theme::k_inset});
    m_detail.create(tree, columns, {.flex_grow = 1});
    auto& detail         = tree.get(m_detail.content())->style;
    detail.gap           = ui_theme::k_gap;
    detail.padding_left  = ui_theme::k_gap;
    detail.padding_right = ui_theme::k_gap;
    const auto footer    = dom_row(tree, panel);
    m_status             = caption(tree, footer, "", ui_theme::k_accent);
    m_reset_all          = dom_button(tree, footer, {}, fit());
    m_revert             = dom_button(tree, footer, {}, fit());
    m_apply_button       = dom_button(tree, footer, {}, fit());
    m_wz_stale_nav = m_wz_stale_list = m_wz_stale_detail = true;
    m_window.layout(tree, extent);
}

auto settings_window::fill_nav() -> void {
    auto&      tree    = *m_p_tree;
    const auto content = m_nav.content();
    clear(tree, content);
    add_nav(content, k_display, "Display", 0);
    add_nav(content, k_all, "Key bindings", 0);
    if (std::ranges::contains(m_v_collapsed, k_all))
        return;
    add_nav(content, k_general, "General", 1);
    const auto children = [&](this const auto& self, int parent, int depth) -> void {
        for (int scope = 0; scope < static_cast<int>(m_compiled.scopes.size()); ++scope)
            if (m_compiled.scopes[scope].parent == parent) {
                add_nav(content, scope, scope_label(scope), depth);
                if (!std::ranges::contains(m_v_collapsed, scope))
                    self(scope, depth + 1);
            }
    };
    children(-1, 1);
    add_nav(content, k_timing, "Timing", 1);
}

auto settings_window::add_nav(handle_dom_node parent, int section, std::string_view label, int depth) -> void {
    auto&      tree                     = *m_p_tree;
    const bool wz_folder                = section == k_all || (section >= 0 && std::ranges::contains(m_compiled.scopes, section, &keymap_compiled::scope::parent));
    const auto item                     = list_item(tree, parent, label, "", ui_theme::k_text, m_section == section, fmt::format("nav/{}", section), [this, section] {
        m_section      = section;
        m_wz_stale_nav = m_wz_stale_list = m_wz_stale_detail = true;
        if (m_action >= 0 && !wz_in_section(m_action))
            select(-1);
    });
    tree.get(item)->style.padding_left += static_cast<float>(depth) * k_indent;
    const auto arrow                    = leading_slot(tree, item, k_arrow_width);
    if (!wz_folder)
        return;
    text(tree, arrow, std::ranges::contains(m_v_collapsed, section) ? "▸" : "▾", ui_theme::k_text_muted);
    tree.get(arrow)->on_click = [this, section] {
        if (std::erase(m_v_collapsed, section) == 0)
            m_v_collapsed.push_back(section);
        m_wz_stale_nav = true;
    };
}

auto settings_window::fill_list() -> void {
    auto&      tree    = *m_p_tree;
    const auto content = m_list.content();
    clear(tree, content);
    if (m_section == k_display) {
        fill_display_list();
        return;
    }
    if (m_section == k_timing) {
        heading(tree, content, "Timing");
        add_stepper(content, "Tap and hold", m_draft.hold_seconds, 0.05f, 0.1f, 1.0f, "s", [this](float value) { m_draft.hold_seconds = value; changed(); });
        add_stepper(content, "Repeat delay", m_draft.repeat_delay, 0.05f, 0.1f, 1.0f, "s", [this](float value) { m_draft.repeat_delay = value; changed(); });
        add_stepper(content, "Repeat every", m_draft.repeat_interval, 0.01f, 0.02f, 0.2f, "s", [this](float value) { m_draft.repeat_interval = value; changed(); });
        return;
    }
    std::vector<std::string> errors;
    for (const auto& issue : m_compiled.issues)
        if (issue.wz_error())
            errors.insert(errors.end(), issue.actions.begin(), issue.actions.end());
    std::vector<std::pair<int, std::vector<int>>> groups;
    for (int scope = -1; scope < static_cast<int>(m_compiled.scopes.size()); ++scope) {
        std::vector<int> actions;
        for (int action = 0; action < static_cast<int>(m_compiled.actions.size()); ++action)
            if (m_compiled.actions[action].scope == scope && wz_in_section(action))
                actions.push_back(action);
        if (!actions.empty())
            groups.emplace_back(scope, std::move(actions));
    }
    for (const auto& [scope, actions] : groups) {
        if (groups.size() > 1)
            heading(tree, content, scope_label(scope));
        for (const auto action : actions) {
            const auto& id    = m_compiled.actions[action].id;
            const auto  color = std::ranges::contains(errors, id)                     ? ui_theme::k_error
                                : binding_of(action) != binding_of(m_applied, action) ? ui_theme::k_accent
                                                                                      : ui_theme::k_text;
            const auto  item  = list_item(tree, content, m_compiled.actions[action].label, summary(action), color, m_action == action, "action/" + id, [this, action] { select(action); });
            text(tree, leading_slot(tree, item, k_mark_width), kind_mark(m_compiled.actions[action].kind), ui_theme::k_text_muted);
        }
    }
}

auto settings_window::fill_detail() -> void {
    auto&      tree    = *m_p_tree;
    const auto content = m_detail.content();
    clear(tree, content);
    m_test_text = m_test_marker = m_display_toggle = {};
    m_p_controls->set_preview_scopes({});
    if (m_section == k_display) {
        fill_display_detail();
        return;
    }
    if (m_section == k_timing) {
        heading(tree, content, "Timing");
        text(tree, content, "A tap is a press released within the tap and hold time; a hold fires once that time passes. Repeating bindings fire on press, again after the repeat delay, then at the repeat rate.", ui_theme::k_text_muted);
        return;
    }
    if (m_action < 0) {
        text(tree, content, "Select a command to see and change its bindings.", ui_theme::k_text_muted);
        return;
    }
    const int   action   = m_action;
    const auto& declared = game_schema().actions[static_cast<size_t>(action)];
    const auto& compiled = m_compiled.actions[action];
    const auto  title    = dom_row(tree, content);
    caption(tree, title, declared.label, ui_theme::k_accent);
    const bool wz_custom = m_draft.overrides.contains(declared.id);
    const auto reset     = keyed(tree, dom_button(tree, title, {.label = U"Reset to default", .wz_enabled = wz_custom}, fit()), "reset");
    if (wz_custom)
        tree.get(reset)->on_click = [this, action, reset] {
            ask(fmt::format("Reset {} to its default bindings?", m_compiled.actions[action].label), U"Reset", reset, [this, action] {
                m_draft.overrides.erase(m_compiled.actions[action].id);
                changed();
            });
        };
    text(tree, content, fmt::format("{} · {}", scope_label(compiled.scope), declared.id), ui_theme::k_text_muted);
    text(tree, content, kind_text(declared.kind), ui_theme::k_text_muted);
    for (const auto& issue : m_compiled.issues)
        if (std::ranges::contains(issue.actions, declared.id))
            text(tree, content, issue.text, issue.wz_error() ? ui_theme::k_error : ui_theme::k_text_muted);
    if (compiled.scope < 0) {
        std::string users;
        for (int other = 0; other < static_cast<int>(m_compiled.actions.size()); ++other) {
            const auto& value  = binding_of(other);
            const auto  refers = [&](const std::vector<binding::entry>& entries) {
                return std::ranges::any_of(entries, [&](const binding::entry& entry) {
                    const auto* id = std::get_if<std::string>(&entry.trigger);
                    return id && *id == declared.id;
                });
            };
            if (refers(value.entries) || std::ranges::any_of(value.terms, [&](const binding::term& term) { return refers(term.entries); }))
                users += fmt::format("{}{} ({})", users.empty() ? "" : ", ", m_compiled.actions[other].label, scope_label(m_compiled.actions[other].scope));
        }
        text(tree, content, users.empty() ? "No command refers to it." : "Used by " + users, ui_theme::k_text_muted);
    }

    switch (declared.kind) {
    case action_kind::once:
        add_entries(content, "Bindings", "Click a trigger to change it. A tap fires when the key is released.", {action});
        break;
    case action_kind::continuous:
        add_entries(content, "Hold to keep on", "On while any of these is held.", {action, -1, continuous_role::held});
        add_entries(content, "Toggle", "Each trigger flips it.", {action, -1, continuous_role::toggle});
        add_entries(content, "Turn on", "Stays on until turned off or a held key is released.", {action, -1, continuous_role::start});
        add_entries(content, "Turn off", "Off, even while held keys are down.", {action, -1, continuous_role::end});
        break;
    case action_kind::axis: {
        const auto& terms = binding_of(action).terms;
        for (size_t term = 0; term < terms.size(); ++term)
            add_entries(content, terms[term].scale < 0 ? "Negative" : "Positive", fmt::format("Adds {:+g} while on.", terms[term].scale), {action, static_cast<int>(term)});
        add_motions(content, action);
        add_response(content, action);
        break;
    }
    }
    add_test(content, action);
}

auto settings_window::add_entries(handle_dom_node parent, std::string_view title, std::string_view hint, target where) -> void {
    auto&       tree    = *m_p_tree;
    const bool  wz_once = m_compiled.actions[where.action].kind == action_kind::once;
    const auto& value   = binding_of(where.action);
    const auto& entries = where.term < 0 ? value.entries : value.terms[static_cast<size_t>(where.term)].entries;
    const auto  prefix  = fmt::format("entry/{}/{}/{}", where.action, where.term, static_cast<int>(where.role));
    heading(tree, parent, title);
    text(tree, parent, hint, ui_theme::k_text_muted);
    bool wz_any{};
    for (size_t i = 0; i < entries.size(); ++i) {
        const auto& entry = entries[i];
        if (!wz_once && where.term < 0 && entry.role != where.role)
            continue;
        wz_any           = true;
        const auto row   = dom_row(tree, parent);
        const auto key   = fmt::format("{}/{}", prefix, i);
        const auto cycle = [where, i, wz_once](binding& changed) {
            auto& item = entries_of(changed, where.term)[i];
            if (wz_once)
                item.when = next_of(k_once_gestures, item.when);
            else if (where.term >= 0) {
                const auto found = std::ranges::find_if(k_term_forms, [&](form value) { return value.role == item.role && value.when == item.when; });
                const auto next  = found == k_term_forms.end() || found + 1 == k_term_forms.end() ? k_term_forms.begin() : found + 1;
                item.role        = next->role;
                item.when        = next->when;
            } else
                item.when = next_of(k_role_gestures, item.when);
        };
        std::string_view form_label;
        if (where.term >= 0) {
            const auto found = std::ranges::find_if(k_term_forms, [&](form value) { return value.role == entry.role && value.when == entry.when; });
            form_label       = found == k_term_forms.end() ? "Custom" : found->label;
        } else if (wz_once || entry.role != continuous_role::held)
            form_label = k_gesture_labels[static_cast<size_t>(entry.when)];
        caption(tree, row, entry_text(entry), ui_theme::k_text);
        if (!form_label.empty())
            keyed(tree, dom_button(tree, row, {.label = to_u32string(form_label), .on_click = [this, where, cycle] { edit(where.action, cycle); }}, fit()), key + "/form");
        keyed(tree, dom_button(tree, row, {.label = U"Remove", .on_click = [this, where, i] {
                                               edit(where.action, [&](binding& changed) {
                                                   auto& list = entries_of(changed, where.term);
                                                   list.erase(list.begin() + static_cast<std::ptrdiff_t>(i));
                                               });
                                           }},
                               fit()),
              key + "/remove");
    }
    if (!wz_any)
        text(tree, parent, "None", ui_theme::k_text_muted);
    const auto add          = dom_row(tree, parent);
    const bool wz_capturing = m_capture == where;
    keyed(tree, dom_button(tree, add, {.label = wz_capturing ? U"Press keys, Esc alone cancels" : U"Add key", .on_click = [this, where] {
                                           m_capture = where;
                                           m_picker.reset();
                                           m_p_controls->begin_capture();
                                           m_wz_stale_detail = true;
                                       },
                                       .wz_selected = wz_capturing},
                           fit()),
          prefix + "/add");
    const bool wz_picking = m_picker == where;
    keyed(tree, dom_button(tree, add, {.label = U"Add reference", .on_click = [this, where, wz_picking] {
                                           m_picker          = wz_picking ? std::nullopt : std::optional{where};
                                           m_wz_stale_detail = true;
                                       },
                                       .wz_selected = wz_picking},
                           fit()),
          prefix + "/refer");
    if (wz_picking)
        add_picker(parent, where);
}

auto settings_window::add_picker(handle_dom_node parent, target where) -> void {
    auto&      tree = *m_p_tree;
    const auto box  = tree.create_box({.padding_left = ui_theme::k_padding, .background_color = ui_theme::k_inset}, parent);
    caption(tree, box, "Take the keys of:", ui_theme::k_text_muted);
    for (int scope = -1; scope < static_cast<int>(m_compiled.scopes.size()); ++scope)
        for (int other = 0; other < static_cast<int>(m_compiled.actions.size()); ++other) {
            const auto& candidate = m_compiled.actions[other];
            if (candidate.scope != scope || candidate.kind == action_kind::axis || other == where.action)
                continue;
            const auto item = list_item(tree, box, candidate.label, fmt::format("{} · {}", scope_label(scope), summary(other)), ui_theme::k_text, false, "pick/" + candidate.id, [this, where, id = candidate.id] {
                m_picker.reset();
                add_entry(where, {id, where.role, gesture::press});
            });
            text(tree, leading_slot(tree, item, k_mark_width), kind_mark(candidate.kind), ui_theme::k_text_muted);
        }
}

auto settings_window::add_motions(handle_dom_node parent, int action) -> void {
    auto&       tree    = *m_p_tree;
    const auto& motions = binding_of(action).motions;
    heading(tree, parent, "Mouse and wheel");
    text(tree, parent, "Movement adds to the value as it happens and is not ramped.", ui_theme::k_text_muted);
    for (size_t i = 0; i < motions.size(); ++i) {
        const auto row = dom_row(tree, parent);
        caption(tree, row, motions[i].scale == 1 ? std::string{motion_label(motions[i].source)} : fmt::format("{} ×{:g}", motion_label(motions[i].source), motions[i].scale), ui_theme::k_text);
        keyed(tree, dom_button(tree, row, {.label = U"Remove", .on_click = [this, action, i] {
                                               edit(action, [&](binding& changed) { changed.motions.erase(changed.motions.begin() + static_cast<std::ptrdiff_t>(i)); });
                                           }},
                               fit()),
              fmt::format("motion/{}/remove", i));
    }
    if (motions.empty())
        text(tree, parent, "None", ui_theme::k_text_muted);
    const auto add = dom_row(tree, parent);
    keyed(tree, dom_button(tree, add, {.label = U"Add movement", .on_click = [this] {
                                           m_wz_motion_picker = !m_wz_motion_picker;
                                           m_wz_stale_detail  = true;
                                       },
                                       .wz_selected = m_wz_motion_picker},
                           fit()),
          "motion/add");
    if (!m_wz_motion_picker)
        return;
    for (const auto source : {motion::mouse_x, motion::mouse_y, motion::wheel_y, motion::wheel_x})
        if (!std::ranges::contains(motions, source, &binding::entry_motion::source))
            keyed(tree, dom_button(tree, add, {.label = to_u32string(motion_label(source)), .on_click = [this, action, source] {
                                                   m_wz_motion_picker = false;
                                                   edit(action, [&](binding& changed) { changed.motions.push_back({source, 1}); });
                                               }},
                                   fit()),
                  fmt::format("motion/pick/{}", static_cast<int>(source)));
}

auto settings_window::add_response(handle_dom_node parent, int action) -> void {
    auto&       tree  = *m_p_tree;
    const auto& value = binding_of(action);
    const auto  shape = value.axis;
    const auto  set   = [this, action](float binding::shape::* field) {
        return [this, action, field](float number) { edit(action, [&](binding& changed) { changed.axis.*field = number; }); };
    };
    heading(tree, parent, "Response");
    if (!value.terms.empty()) {
        add_stepper(parent, "Dead zone", shape.dead_zone, 0.05f, 0, 0.9f, "", set(&binding::shape::dead_zone));
        add_stepper(parent, "Rise", shape.rise, 0.5f, 0, 20, "/s", set(&binding::shape::rise));
        add_stepper(parent, "Fall", shape.fall, 0.5f, 0, 20, "/s", set(&binding::shape::fall));
        add_stepper(parent, "Linger", shape.linger, 0.05f, 0, 1, "s", set(&binding::shape::linger));
        add_stepper(parent, "Curve", shape.exponent, 0.25f, 0.5f, 4, "", set(&binding::shape::exponent));
    }
    add_stepper(parent, "Sensitivity", shape.sensitivity, 0.1f, 0.1f, 5, "", set(&binding::shape::sensitivity));
    const auto line = dom_row(tree, parent);
    caption(tree, line, "Inverted", ui_theme::k_text_muted, 110);
    keyed(tree, dom_button(tree, line, {.label = shape.wz_inverted ? U"Yes" : U"No", .on_click = [this, action] { edit(action, [](binding& changed) { changed.axis.wz_inverted = !changed.axis.wz_inverted; }); }}, fit()), "inverted");
    if (value.terms.empty())
        return;

    // Scaled so a sensitivity above one still fits.
    text(tree, parent, "Output against the ramped input. Rise and fall set how fast the input ramps.", ui_theme::k_text_muted);
    const auto  plot  = tree.create_box({.width_mode = dom_size_mode::fixed, .width = k_plot_width, .height_mode = dom_size_mode::fixed, .height = k_plot_height, .background_color = ui_theme::k_inset}, parent);
    const float top   = std::max(1.0f, shape.sensitivity);
    const float width = k_plot_width / k_plot_bars;
    for (int bar = 0; bar < k_plot_bars; ++bar) {
        const float height = std::round(std::clamp(shaped(shape, (static_cast<float>(bar) + 0.5f) / k_plot_bars) / top, 0.0f, 1.0f) * k_plot_height);
        if (height > 0)
            tree.create_box({
                                .position         = glm::vec2{std::round(static_cast<float>(bar) * width), k_plot_height - height},
                                .width_mode       = dom_size_mode::fixed,
                                .width            = std::max(1.0f, std::round(width) - 1),
                                .height_mode      = dom_size_mode::fixed,
                                .height           = height,
                                .background_color = ui_theme::k_selected
            },
                            plot);
    }
    m_test_marker = tree.create_box({
                                        .position     = glm::vec2{0, k_plot_height},
                                        .width_mode   = dom_size_mode::fixed,
                                        .width        = k_plot_width,
                                        .height_mode  = dom_size_mode::fixed,
                                        .height       = 2,
                                        .depth_offset = 2
    },
                                    plot);
}

auto settings_window::add_test(handle_dom_node parent, int action) -> void {
    auto&      tree  = *m_p_tree;
    const auto scope = m_compiled.actions[action].scope;
    heading(tree, parent, "Test");
    if (scope < 0) {
        text(tree, parent, "Try it through a command that refers to it.", ui_theme::k_text_muted);
        return;
    }
    text(tree, parent, "Use the bindings here: the draft is tried as it is, before Apply.", ui_theme::k_text_muted);
    m_test_text                   = text(tree, parent, "");
    const scope_request request[] = {
        {scope, 0, true}
    };
    m_p_controls->set_preview_scopes(request);
}

auto settings_window::update_test() -> void {
    auto&       tree      = *m_p_tree;
    auto*       p_text    = tree.get(m_test_text);
    const auto* p_preview = m_p_controls->preview();
    if (!p_text || !p_preview || m_action < 0)
        return;
    switch (m_compiled.actions[m_action].kind) {
    case action_kind::once:
        m_fired      += p_preview->count(m_action, resolver::change_kind::fired);
        p_text->text  = to_u32string(fmt::format("Fired {} time{}", m_fired, m_fired == 1 ? "" : "s"));
        break;
    case action_kind::continuous:
        p_text->text = p_preview->wz_active(m_action) ? U"On" : U"Off";
        break;
    case action_kind::axis: {
        const auto value = p_preview->axis(m_action);
        p_text->text     = to_u32string(binding_of(m_action).motions.empty() ? fmt::format("Value {:+.2f}", value.value) : fmt::format("Value {:+.2f}, movement {:+.1f}", value.value, value.delta));
        if (auto* p_marker = tree.get(m_test_marker)) {
            const float top                  = std::max(1.0f, binding_of(m_action).axis.sensitivity);
            const float height               = std::round(std::clamp(std::abs(value.value) / top, 0.0f, 1.0f) * k_plot_height);
            p_marker->style.position         = glm::vec2{0, std::min(k_plot_height - 2, k_plot_height - height)};
            p_marker->style.background_color = value.value != 0 ? ui_theme::k_text : glm::vec4{};
        }
        break;
    }
    }
}

auto settings_window::fill_display_list() -> void {
    auto&       tree    = *m_p_tree;
    const auto  content = m_list.content();
    const auto& draft   = m_display_draft;
    const auto& applied = m_display_applied;
    const auto  item    = [&](display_item which, std::string_view label, std::string_view detail, bool wz_changed) {
        list_item(tree, content, label, detail, wz_changed ? ui_theme::k_accent : ui_theme::k_text, m_display_item == which, fmt::format("display/{}", static_cast<int>(which)), [this, which] {
            m_display_item  = which;
            m_wz_stale_list = m_wz_stale_detail = true;
        });
    };
    heading(tree, content, "Display");
    item(display_item::frame_rate_limit, "Frame rate limit", frame_rate_text(draft), draft.wz_frame_rate_limited != applied.wz_frame_rate_limited || draft.frame_rate_limit != applied.frame_rate_limit);
    item(display_item::vsync, "VSync", draft.wz_vsync ? "On" : "Off", draft.wz_vsync != applied.wz_vsync);
}

auto settings_window::fill_display_detail() -> void {
    auto&      tree       = *m_p_tree;
    const auto content    = m_detail.content();
    const auto toggle_row = [&](std::string_view label, std::string_view key) {
        const auto row = dom_row(tree, content);
        caption(tree, row, label, ui_theme::k_text_muted, 140);
        m_display_toggle = keyed(tree, dom_button(tree, row, {}, fit()), key);
    };
    switch (m_display_item) {
    case display_item::frame_rate_limit: {
        heading(tree, content, "Frame rate limit");
        text(tree, content, "Draws at most this many frames per second, which saves power and keeps the graphics card cooler. With VSync on, the display's refresh rate limits it too.", ui_theme::k_text_muted);
        toggle_row("Limit frame rate", "display/limited");
        auto& slider              = m_frame_rate_slider;
        slider.range              = {30, 240};
        slider.override_range     = dom_slider_range{graphics::k_frame_rate_limit_low, graphics::k_frame_rate_limit_high};
        slider.increment          = 1;
        slider.decimals           = 0;
        slider.recommended_values = {30, 60, 120, 144, 240};
        slider.on_change          = [this](float value) {
            m_display_draft.frame_rate_limit = value;
            display_changed();
        };
        const auto row = dom_row(tree, content);
        slider.create(tree, row, *m_p_atlas, {.flex_grow = 1});
        caption(tree, row, "fps", ui_theme::k_text_muted, 24);
        text(tree, content, fmt::format("Drag to pick a rate, or type one from {:.0f} to {:.0f}.", graphics::k_frame_rate_limit_low, graphics::k_frame_rate_limit_high), ui_theme::k_text_muted);
        break;
    }
    case display_item::vsync:
        heading(tree, content, "VSync");
        text(tree, content, "Shows each frame at the display's next refresh: no tearing, and no more frames than the refresh rate. Off shows each frame as soon as it is ready, sooner but with possible tearing.", ui_theme::k_text_muted);
        toggle_row("VSync", "display/vsync");
        break;
    }
}

auto settings_window::update_display() -> void {
    if (m_section != k_display)
        return;
    auto& tree  = *m_p_tree;
    auto& draft = m_display_draft;
    switch (m_display_item) {
    case display_item::frame_rate_limit:
        dom_button_set(tree, m_display_toggle, {.label = draft.wz_frame_rate_limited ? U"On" : U"Off", .on_click = [this] {
                                                    m_display_draft.wz_frame_rate_limited = !m_display_draft.wz_frame_rate_limited;
                                                    display_changed();
                                                },
                                                .wz_selected = draft.wz_frame_rate_limited});
        m_frame_rate_slider.sync(draft.frame_rate_limit, !draft.wz_frame_rate_limited);
        break;
    case display_item::vsync:
        dom_button_set(tree, m_display_toggle, {.label = draft.wz_vsync ? U"On" : U"Off", .on_click = [this] {
                                                    m_display_draft.wz_vsync = !m_display_draft.wz_vsync;
                                                    display_changed();
                                                },
                                                .wz_selected = draft.wz_vsync});
        break;
    }
}

auto settings_window::display_changed() -> void {
    m_wz_stale_list = true;
    m_question.reset();
}

auto settings_window::add_stepper(handle_dom_node parent, std::string_view label, float value, float step, float low, float high, std::string_view unit, std::function<void(float)> set) -> void {
    auto&      tree  = *m_p_tree;
    const auto line  = dom_row(tree, parent);
    const auto nudge = [=](float direction) {
        return [=] { set(std::clamp(std::round(value / step + direction) * step, low, high)); };
    };
    caption(tree, line, label, ui_theme::k_text_muted, 110);
    keyed(tree, dom_button(tree, line, {.label = U"-", .on_click = nudge(-1), .wz_enabled = value > low}, fit()), fmt::format("step/{}/-", label));
    caption(tree, line, unit == "/s" && value == 0 ? "instant" : fmt::format("{:.2f}{}", value, unit), ui_theme::k_text, 64);
    keyed(tree, dom_button(tree, line, {.label = U"+", .on_click = nudge(1), .wz_enabled = value < high}, fit()), fmt::format("step/{}/+", label));
}

auto settings_window::wz_in_section(int action) const -> bool {
    const auto scope = m_compiled.actions[action].scope;
    switch (m_section) {
    case k_all:
        return true;
    case k_display:
    case k_timing:
        return false;
    case k_general:
        return scope < 0;
    default:
        return scope >= 0 && m_compiled.wz_ancestor(m_section, scope);
    }
}

auto settings_window::summary(int action) const -> std::string {
    auto keys = m_compiled.actions[action].scope < 0 ? referenced_keys(action, 0) : keys_text(m_compiled, action);
    return keys.empty() ? "unbound" : keys;
}

auto settings_window::entry_text(const binding::entry& entry) const -> std::string {
    if (const auto* keys = std::get_if<chord>(&entry.trigger))
        return chord_text(*keys);
    const auto& id     = std::get<std::string>(entry.trigger);
    const auto  target = m_compiled.find_action(id);
    if (target < 0)
        return "→ " + id;
    const auto keys = referenced_keys(target, 0);
    return fmt::format("→ {} ({})", m_compiled.actions[target].label, keys.empty() ? "unbound" : keys);
}

// What a reference takes: every entry of a once action, the held entries of a continuous one.
auto settings_window::referenced_keys(int action, int depth) const -> std::string {
    std::string keys;
    if (depth > 8)
        return keys;
    const bool wz_once = m_compiled.actions[action].kind == action_kind::once;
    for (const auto& entry : binding_of(action).entries) {
        if (!wz_once && entry.role != continuous_role::held)
            continue;
        std::string text;
        if (const auto* chord_keys = std::get_if<chord>(&entry.trigger))
            text = chord_text(*chord_keys);
        else if (const auto next = m_compiled.find_action(std::get<std::string>(entry.trigger)); next >= 0)
            text = referenced_keys(next, depth + 1);
        if (!text.empty())
            keys += (keys.empty() ? "" : "/") + text;
    }
    return keys;
}

auto settings_window::binding_of(const input::keymap& settings, int action) const -> const binding& {
    const auto& declared = game_schema().actions[static_cast<size_t>(action)];
    const auto  found    = settings.overrides.find(declared.id);
    return found == settings.overrides.end() ? declared.defaults : found->second;
}

auto settings_window::edit(int action, std::function<void(binding&)> change) -> void {
    const auto& declared = game_schema().actions[static_cast<size_t>(action)];
    auto        value    = binding_of(action);
    change(value);
    if (value == declared.defaults)
        m_draft.overrides.erase(declared.id);
    else
        m_draft.overrides.insert_or_assign(declared.id, std::move(value));
    changed();
}

auto settings_window::add_entry(target where, binding::entry entry) -> void {
    edit(where.action, [&](binding& value) {
        auto& list = entries_of(value, where.term);
        if (!std::ranges::contains(list, entry))
            list.push_back(std::move(entry));
    });
}

auto settings_window::changed() -> void {
    m_compiled      = compile(game_schema(), m_draft);
    m_wz_stale_list = m_wz_stale_detail = true;
    m_question.reset();
    if (m_p_controls && m_p_tree && m_p_tree->get(m_window.frame()))
        m_p_controls->set_preview(&m_compiled);
}

auto settings_window::ask(std::string text, std::u32string label, handle_dom_node source, std::function<void()> run) -> void {
    m_question = question{std::move(text), std::move(label), source, std::move(run)};
    m_focus    = m_revert;
}

auto settings_window::dismiss() -> bool {
    if (m_question) {
        m_focus = m_question->source;
        m_question.reset();
        return true;
    }
    if (!m_picker && !m_wz_motion_picker)
        return false;
    m_picker.reset();
    m_wz_motion_picker = false;
    m_wz_stale_detail  = true;
    return true;
}

auto settings_window::select(int action) -> void {
    if (m_capture)
        m_p_controls->cancel_capture();
    m_capture.reset();
    m_picker.reset();
    m_wz_motion_picker = false;
    m_action           = action;
    m_fired            = 0;
    m_detail.scroll_to_top();
    m_wz_stale_list = m_wz_stale_detail = true;
}
