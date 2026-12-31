#include "ui/inspector_window.hpp"
#include "ui/dom_widgets.hpp"
#include "ui/gameplay_tooltips.hpp"
#include "utils/utf8.hpp"

namespace {
constexpr float k_name_width = 230, k_indent = 14, k_pin_width = 18;
}

auto inspector_window::prepare(dom_tree& tree, handle_dom_node parent, const client_state& client, uint64_t terrain_seed, inspector_shared_state& shared, glm::vec2 extent, dom_interaction_state& interaction) -> void {
    if (!target)
        return hide(tree, interaction);
    if (m_window.bounds.size == glm::vec2{}) {
        m_window.bounds = {
            {std::max(16.0f, extent.x - 520 - 16), 80             },
            {520,            std::min(720.0f,      extent.y - 140)}
        };
        m_window.minimum = {360, 200};
    }
    if (!interaction.wz_dragging())
        m_window.cancel_drag();
    inspector_rows rows(shared.toggled);
    auto           title = inspect_object(rows, client, terrain_seed, *target);
    if (!title) {
        rows.rows.clear();
        rows.rows.push_back({.path = "gone", .name = "Gone", .value = "No longer in view or no longer exists."});
        title = m_title.empty() ? std::string{"Inspector"} : m_title;
    }
    const auto same_rows = [&] {
        return rows.rows.size() == m_rows.size() && std::ranges::equal(rows.rows, m_rows, [](const inspector_row& a, const inspector_row& b) {
                   return a.path == b.path && a.wz_compound == b.wz_compound && a.wz_expanded == b.wz_expanded;
               });
    };
    if (m_shown != target) {
        m_view.scroll_to_top();
        m_wz_dirty = true;
    }
    if (!tree.get(m_window.frame())) {
        m_window.raise();
        m_wz_dirty = true;
    }
    const bool wz_same = same_rows();
    m_rows             = std::move(rows.rows);
    if (m_wz_dirty || *title != m_title || !wz_same)
        rebuild(tree, parent, *title, shared, extent, interaction);
    else
        for (size_t i = 0; i < m_rows.size(); ++i)
            if (auto* p_value = tree.get(m_v_values[i]))
                p_value->text = to_u32string(m_rows[i].value);
    m_window.layout(tree, extent);
}

auto inspector_window::hide(dom_tree& tree, dom_interaction_state& interaction) -> void {
    if (!tree.get(m_window.frame()))
        return;
    interaction.reset(tree);
    tree.destroy(m_window.frame());
    m_window.cancel_drag();
}

auto inspector_window::rebuild(dom_tree& tree, handle_dom_node parent, std::string_view title, inspector_shared_state& shared, glm::vec2 extent, dom_interaction_state& interaction) -> void {
    interaction.reset(tree);
    tree.destroy(m_window.frame());
    m_window.cancel_drag();
    m_wz_dirty = false;
    m_shown    = target;
    m_title    = std::string{title};
    m_window.create(tree, parent, to_u32string(fmt::format("Inspect · {}", title)), std::nullopt, {.on_close = [this] { target.reset(); }});
    const auto panel = dom_panel(tree, m_window.content(), {.flex_grow = 1});
    m_view.create(tree, panel, {.flex_grow = 1});
    const auto list           = m_view.content();
    tree.get(list)->style.gap = 1;
    m_v_values.clear();
    auto& pins = pins_of(shared.settings, *target);
    for (const auto& row : m_rows) {
        const auto line      = dom_row(tree, list, {.highlight_color = row.wz_compound ? ui_theme::k_hover : glm::vec4{}});
        const bool wz_pinned = std::ranges::contains(pins, row.path);
        const auto pin       = tree.create_box({.width_mode = dom_size_mode::fixed, .width = k_pin_width, .flex_shrink = 0, .highlight_color = ui_theme::k_hover}, line);
        tree.create_text(wz_pinned ? U"●" : U"○", {.color = wz_pinned ? ui_theme::k_accent : ui_theme::k_text_muted}, {}, pin);
        tree.get(pin)->on_click = [this, &shared, path = row.path] {
            auto& pins = pins_of(shared.settings, *target);
            if (const auto found = std::ranges::find(pins, path); found != pins.end())
                pins.erase(found);
            else
                pins.push_back(path);
            shared.wz_settings_changed = true;
            m_wz_dirty                 = true;
        };
        tree.get(pin)->tooltip = [wz_pinned](dom_tree& tree, handle_dom_node box) { tree.create_text(wz_pinned ? U"Shown in the hover tooltip; click to remove it" : U"Click to show it in the hover tooltip", {.color = ui_theme::k_text}, {}, box); };
        if (row.p_stack)
            show_item_stack(tree, line, row.p_stack, shared);
        const auto name_box  = tree.create_box({.width_mode = dom_size_mode::fixed, .width = k_name_width, .padding_left = k_indent * row.depth, .flex_shrink = 0}, line);
        const auto name      = row.wz_compound ? fmt::format("{} {}", row.wz_expanded ? "▾" : "▸", row.name) : row.name;
        const auto name_tint = row.depth == 0 ? ui_theme::k_accent : row.wz_compound ? ui_theme::k_text
                                                                                     : ui_theme::k_text_muted;
        tree.create_text(to_u32string(name), {.color = name_tint}, {}, name_box);
        const auto value_box = tree.create_box({.width_mode = dom_size_mode::fixed, .flex_grow = 1}, line);
        m_v_values.push_back(tree.create_text(to_u32string(row.value), {.color = row.wz_compound ? ui_theme::k_text_muted : ui_theme::k_text}, {}, value_box));
        if (row.wz_compound)
            tree.get(line)->on_click = [this, &shared, path = row.path] {
                if (!shared.toggled.erase(path))
                    shared.toggled.insert(path);
                m_wz_dirty = true;
            };
        if (!row.description.empty())
            tree.get(line)->tooltip = [description = row.description](dom_tree& tree, handle_dom_node box) { tree.create_text(to_u32string(description), {.color = ui_theme::k_text}, {}, box); };
    }
    m_window.layout(tree, extent);
}
