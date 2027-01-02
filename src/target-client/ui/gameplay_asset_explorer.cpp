#include "ui/gameplay_asset_explorer.hpp"
#include "ui/dom_widgets.hpp"
#include <map>

namespace {

constexpr float k_mark_width = 64, k_walk_width = 64, k_indent = 16;

auto text(handle_dom_node parent, dom_tree& tree, std::string_view value, dom_style style = {}, glm::vec4 color = ui_theme::k_text) -> handle_dom_node {
    return tree.create_text(to_u32string(value), {.color = color, .warn_fractional_glyphs = true}, style, parent);
}

// Text lined up with the label of a button beside it.
constexpr dom_style k_beside_button{.padding_top = ui_theme::k_button_padding_y, .flex_grow = 1};

auto cell_style(float width) -> dom_style { return {.width_mode = dom_size_mode::fixed, .width = width, .flex_shrink = 0}; }

auto carried(uint64_t carrier) -> std::string { return carrier ? fmt::format(" (in {})", carrier) : ""; }
}

auto gameplay_asset_explorer::grouped(const vessel_snapshot& snapshot, std::vector<list_row> assets) const -> std::vector<list_row> {
    std::multimap<group_sim_physics_id, list_row> by_group;
    size_t                                        next{};
    for (const auto& vessel : snapshot.vessels)
        by_group.emplace(vessel.group_sim_physics, std::move(assets[next++]));
    for (const auto& walker : snapshot.character_walkers)
        by_group.emplace(walker.group_sim_physics, std::move(assets[next++]));

    std::vector<list_row> rows;
    for (const auto& tick_group : snapshot.groups_sim_tick) {
        const auto key = fmt::format("tick/{}", tick_group.id);
        rows.push_back({.name = fmt::format("Tick group {} · lag {}", tick_group.id, snapshot.tick - tick_group.tick), .folder = key});
        if (m_folded.contains(key))
            continue;
        for (const auto& physics : snapshot.groups_sim_physics) {
            if (physics.group_sim_tick != tick_group.id)
                continue;
            const auto physics_key = fmt::format("physics/{}", physics.id);
            rows.push_back({.name = fmt::format("Physics group {} · {} inside · origin {:.0f} m/s", physics.id, by_group.count(physics.id), glm::length(physics.origin_velocity)), .depth = 1, .folder = physics_key});
            if (m_folded.contains(physics_key))
                continue;
            for (auto [member, last] = by_group.equal_range(physics.id); member != last; ++member) {
                member->second.depth = 2;
                rows.push_back(std::move(member->second));
            }
        }
    }
    return rows;
}

auto gameplay_asset_explorer::prepare(dom_tree& tree, handle_dom_node parent, player_game_control_mode_allowed allowed_control_modes, const world_engine_settings& engine, uint64_t player, const vessel_snapshot& snapshot, gameplay_focus active, const std::set<gameplay_asset>& marked, glm::vec2 extent, dom_interaction_state& interaction) -> void {
    m_p_tree = &tree;
    std::vector<gameplay_focus> views;
    views.push_back(default_gameplay_focus(allowed_control_modes));
    std::vector<list_row> rows;
    for (const auto& vessel : snapshot.vessels) {
        const gameplay_asset asset{gameplay_asset_kind::vessel, vessel.id};
        rows.push_back({.name = gameplay_asset_name(asset) + carried(vessel.carrier), .asset = asset});
    }
    for (const auto& walker : snapshot.character_walkers) {
        const gameplay_asset asset{gameplay_asset_kind::character, walker.id};
        auto&                row = rows.emplace_back(list_row{.name = gameplay_asset_name(asset) + carried(walker.carrier), .asset = asset});
        if (allowed_control_modes.piloting && player && walker.player == player)
            row.walk = {.mode = player_game_control_mode::walker, .character = walker.id};
    }
    if (m_wz_groups_shown)
        rows = grouped(snapshot, std::move(rows));
    std::optional<bool> can_create_character;
    if (allowed_control_modes.wz_debug_free_camera || allowed_control_modes.piloting)
        can_create_character = snapshot.character_walkers.size() < engine.character_walkers;
    m_wz_create_here = allowed_control_modes.wz_debug_free_camera;

    if (m_window.bounds.size == glm::vec2{}) {
        m_window.bounds = {
            {std::max(16.0f, (extent.x - 500) / 2), 60             },
            {500,            std::min(640.0f,       extent.y - 120)}
        };
        m_window.minimum = {420, 300};
    }
    if (!interaction.wz_dragging())
        m_window.cancel_drag();

    if (!tree.get(m_window.frame()))
        m_window.raise();
    const bool wz_structure = !tree.get(m_panel) || views.size() != m_view_buttons.size() || can_create_character.has_value() != m_can_create_character.has_value();
    m_views                 = std::move(views);
    m_list_rows             = std::move(rows);
    m_can_create_character  = can_create_character;
    if (wz_structure)
        rebuild(parent, extent, interaction);
    while (m_rows.size() < m_list_rows.size())
        add_row();
    for (; m_rows.size() > m_list_rows.size(); m_rows.pop_back())
        tree.destroy(m_rows.back().line);

    if (auto* p_current = tree.get(m_current))
        p_current->text = to_u32string("Current view: " + focus_label(active));
    for (size_t i = 0; i < m_views.size(); ++i)
        dom_button_set(tree, m_view_buttons[i], {.label = to_u32string(focus_label(m_views[i])), .on_click = [this, view = m_views[i]] { selection = view; }, .wz_selected = m_views[i] == active});
    if (m_can_create_character)
        dom_button_set(tree, m_create_character, {.label      = !*m_can_create_character ? U"Character limit reached" : m_wz_create_here ? U"Create character here"
                                                                                                                                         : U"Create character at the world spawn",
                                                  .on_click   = [this] { create_character_requested = true; },
                                                  .wz_enabled = *m_can_create_character});
    if (auto* p_empty = tree.get(m_empty))
        p_empty->text = m_list_rows.empty() ? U"No vessels or characters in session" : U"";
    dom_button_set(tree, m_show_groups, {.label = U"Show simulation groups", .on_click = [this] { m_wz_groups_shown = !m_wz_groups_shown; m_list.scroll_to_top(); }, .wz_selected = m_wz_groups_shown});
    for (size_t i = 0; i < m_rows.size(); ++i) {
        const auto& nodes     = m_rows[i];
        const auto& row       = m_list_rows[i];
        const bool  wz_folder = !row.folder.empty();
        auto&       label     = *tree.get(nodes.label);
        auto&       name      = *tree.get(nodes.name);
        name.text             = to_u32string(row.name);
        if (wz_folder)
            name.text = std::u32string{m_folded.contains(row.folder) ? ui_theme::k_fold_closed : ui_theme::k_fold_open} + U" " + name.text;
        name.text_style.color             = wz_folder ? ui_theme::k_text_muted : ui_theme::k_text;
        label.style.padding_left          = k_indent * static_cast<float>(row.depth);
        label.style.highlight_color       = wz_folder ? ui_theme::k_hover : glm::vec4{};
        label.style.wz_focusable          = wz_folder;
        label.on_click                    = !wz_folder ? std::function<void()>{} : [this, folder = row.folder] {
            if (!m_folded.erase(folder))
                m_folded.insert(folder);
        };
        // A folder's name takes the whole row.
        tree.get(nodes.mark)->style.width = wz_folder ? 0 : k_mark_width;
        tree.get(nodes.walk)->style.width = wz_folder ? 0 : k_walk_width;
        dom_button_set(tree, nodes.mark, {.label = U"Mark", .on_click = [this, asset = row.asset] { mark_toggled = asset; }, .wz_selected = row.asset && marked.contains(*row.asset), .wz_hidden = !row.asset});
        dom_button_set(tree, nodes.walk, {.label = U"Walk", .on_click = [this, walk = row.walk] { selection = walk; }, .wz_selected = row.walk == active, .wz_hidden = !row.walk});
    }

    m_window.layout(tree, extent);
}

auto gameplay_asset_explorer::hide(dom_tree& tree, dom_interaction_state& interaction) -> void {
    if (!tree.get(m_window.frame()))
        return;
    interaction.reset(tree);
    tree.destroy(m_window.frame());
    m_window.cancel_drag();
}

auto gameplay_asset_explorer::add_row() -> void {
    auto& tree  = *m_p_tree;
    auto& nodes = m_rows.emplace_back();
    nodes.line  = dom_row(tree, m_list.content());
    nodes.label = tree.create_box(k_beside_button, nodes.line);
    nodes.name  = text(nodes.label, tree, "");
    nodes.mark  = dom_button(tree, nodes.line, {.wz_hidden = true}, cell_style(k_mark_width));
    nodes.walk  = dom_button(tree, nodes.line, {.wz_hidden = true}, cell_style(k_walk_width));
}

auto gameplay_asset_explorer::rebuild(handle_dom_node parent, glm::vec2 extent, dom_interaction_state& interaction) -> void {
    auto& tree = *m_p_tree;
    interaction.reset(tree);
    tree.destroy(m_window.frame());
    m_window.cancel_drag();
    m_view_buttons.clear();
    m_rows.clear();
    m_window.create(tree, parent, U"Gameplay assets", std::nullopt, {.on_close = [this] { open = false; }});
    tree.get(m_window.content())->scope = static_cast<int>(input::scope_id::explorer);
    m_panel                             = dom_panel(tree, m_window.content(), {.flex_grow = 1});
    m_current                           = text(m_panel, tree, "");
    for (size_t i = 0; i < m_views.size(); ++i)
        m_view_buttons.push_back(dom_button(tree, m_panel, {}));
    m_create_character = {};
    if (m_can_create_character)
        m_create_character = dom_button(tree, dom_row(tree, m_panel), {}, {.flex_grow = 1});
    m_show_groups = dom_button(tree, m_panel, {}, dom_fit());
    m_list.create(tree, m_panel, {.flex_grow = 1});
    tree.get(m_list.content())->style.gap = ui_theme::k_gap;
    m_empty                               = text(m_list.content(), tree, "", {.position = glm::vec2{}}, ui_theme::k_text_muted);
    m_window.layout(tree, extent);
}
