#include "ui/gameplay_asset_explorer.hpp"
#include "ui/dom_widgets.hpp"
#include <cmath>

namespace {

struct column {
    std::string_view title;
    float            width;
};
constexpr std::array k_columns{
    column{"Pilot",   64},
    column{"Build",   64},
    column{"Observe", 80}
};

auto text(handle_dom_node parent, dom_tree& tree, std::string_view value, dom_style style = {}, glm::vec4 color = ui_theme::k_text) -> handle_dom_node {
    return tree.create_text(to_u32string(value), {.color = color, .warn_fractional_glyphs = true}, style, parent);
}

// Text lined up with the label of a button beside it.
constexpr dom_style k_beside_button{.padding_top = ui_theme::k_button_padding_y, .flex_grow = 1};

auto cell_style(size_t column) -> dom_style { return {.width_mode = dom_size_mode::fixed, .width = k_columns[column].width, .flex_shrink = 0}; }

auto carried(uint64_t carrier) -> std::string { return carrier ? fmt::format(" (in {})", carrier) : ""; }

// Lists at most six members per line; the rest are counted.
auto member_line(std::string_view title, const auto& members, uint64_t physics) -> std::string {
    std::string text;
    size_t      shown{}, hidden{};
    for (const auto& member : members) {
        if (member.group_sim_physics != physics)
            continue;
        if (shown == 6)
            ++hidden;
        else
            text += fmt::format("{}{}{}", shown++ ? ", " : "", member.id, carried(member.carrier));
    }
    return shown ? fmt::format("    {} {}{}", title, text, hidden ? fmt::format(" +{}", hidden) : "") : "";
}

auto group_sim_lines(const vessel_snapshot& snapshot) -> std::vector<std::string> {
    std::vector<std::string> lines;
    for (const auto& tick_group : snapshot.groups_sim_tick) {
        const auto count = std::ranges::count(snapshot.vessels, tick_group.id, &vessel_state::group_sim_tick);
        lines.push_back(fmt::format("Tick group {}: lag {}, {} vessels", tick_group.id, snapshot.tick - tick_group.tick, count));
        for (const auto& physics : snapshot.groups_sim_physics) {
            if (physics.group_sim_tick != tick_group.id)
                continue;
            // Rounded so the panel only rebuilds when the origin speed visibly changes.
            lines.push_back(fmt::format("  Physics group {}: origin moving {:.0f} m/s", physics.id, glm::length(physics.origin_velocity)));
            for (auto line : {member_line("Vessels", snapshot.vessels, physics.id), member_line("Characters", snapshot.character_walkers, physics.id), member_line("Crates", snapshot.cargo_crates, physics.id)})
                if (!line.empty())
                    lines.push_back(std::move(line));
        }
    }
    return lines;
}
}

auto gameplay_asset_explorer::prepare(dom_tree& tree, handle_dom_node parent, player_game_control_mode_allowed allowed_control_modes, const world_engine_settings& engine, uint64_t player, const vessel_snapshot& snapshot, gameplay_focus active, glm::vec2 extent, dom_interaction_state& interaction) -> void {
    m_p_tree = &tree;
    std::vector<gameplay_focus> views;
    if (allowed_control_modes.spectator)
        views.push_back({player_game_control_mode::spectator});
    if (views.empty())
        views.push_back({player_game_control_mode::fixed});
    std::vector<asset_row> asset_rows;
    for (const auto& vessel : snapshot.vessels) {
        auto& row = asset_rows.emplace_back(fmt::format("Vessel {}{}", vessel.id, carried(vessel.carrier)));
        if (allowed_control_modes.may_pilot(player, vessel.owner))
            row.cells[0] = {player_game_control_mode::pilot, vessel.id};
        if (allowed_control_modes.spectator && player == vessel.owner)
            row.cells[1] = {player_game_control_mode::build, vessel.id};
        if (allowed_control_modes.spectator)
            row.cells[2] = {player_game_control_mode::spectator, vessel.id};
    }
    for (const auto& walker : snapshot.character_walkers) {
        auto& row = asset_rows.emplace_back(fmt::format("Character {}{}", walker.id, carried(walker.carrier)));
        if (allowed_control_modes.may_pilot(player, walker.owner))
            row.cells[0] = {.mode = player_game_control_mode::walker, .character = walker.id};
    }
    std::optional<bool> can_create_vessel, can_create_character;
    if (allowed_control_modes.spectator) {
        can_create_vessel    = snapshot.vessels.size() < engine.vessels;
        can_create_character = snapshot.character_walkers.size() < engine.character_walkers;
    }

    if (m_window.bounds.size == glm::vec2{}) {
        m_window.bounds = {
            {std::max(16.0f, (extent.x - 400) / 2), 60             },
            {400,            std::min(640.0f,       extent.y - 120)}
        };
        m_window.minimum = {360, 300};
    }
    if (!interaction.wz_dragging())
        m_window.cancel_drag();

    if (!tree.get(m_window.frame()))
        m_window.raise();
    const bool wz_structure = !tree.get(m_panel) || views.size() != m_view_buttons.size() || can_create_vessel.has_value() != m_can_create_vessel.has_value();
    m_views                 = std::move(views);
    m_asset_rows            = std::move(asset_rows);
    m_can_create_vessel     = can_create_vessel;
    m_can_create_character  = can_create_character;
    m_crates                = snapshot.cargo_crates.size();
    if (wz_structure)
        rebuild(parent, extent, interaction);
    while (m_rows.size() < m_asset_rows.size())
        add_row();
    for (; m_rows.size() > m_asset_rows.size(); m_rows.pop_back())
        tree.destroy(m_rows.back().line);

    if (auto* p_current = tree.get(m_current))
        p_current->text = to_u32string("Current view: " + focus_label(active));
    for (size_t i = 0; i < m_views.size(); ++i)
        dom_button_set(tree, m_view_buttons[i], {.label = to_u32string(focus_label(m_views[i])), .on_click = [this, view = m_views[i]] { selection = view; }, .wz_selected = m_views[i] == active});
    if (m_can_create_vessel) {
        dom_button_set(tree, m_create_vessel, {.label = *m_can_create_vessel ? U"Create vessel here" : U"Vessel limit reached", .on_click = [this] { create_requested = true; }, .wz_enabled = *m_can_create_vessel});
        dom_button_set(tree, m_create_character, {.label = *m_can_create_character ? U"Create character here" : U"Character limit reached", .on_click = [this] { create_character_requested = true; }, .wz_enabled = *m_can_create_character});
        dom_button_set(tree, m_create_crate, {.label = m_crates < engine.cargo_crates ? U"Create crate ahead" : U"Crate limit reached", .on_click = [this] { create_crate_requested = true; }, .wz_enabled = m_crates < engine.cargo_crates});
        dom_button_set(tree, m_remove_crate, {.label = U"Remove newest crate", .on_click = [this] { remove_crate_requested = true; }, .wz_enabled = m_crates > 0});
        dom_button_set(tree, m_fill_crate, {.label = U"Fill newest crate with sample items", .on_click = [this] { fill_crate_requested = true; }, .wz_enabled = m_crates > 0});
    }
    if (auto* p_empty = tree.get(m_empty))
        p_empty->text = m_asset_rows.empty() ? U"No vessels or characters in session" : U"";
    for (size_t i = 0; i < m_rows.size(); ++i) {
        const auto& nodes = m_rows[i];
        const auto& row   = m_asset_rows[i];
        if (auto* p_name = tree.get(nodes.name))
            p_name->text = to_u32string(row.name);
        for (size_t column = 0; column < k_columns.size(); ++column) {
            const auto choice = row.cells[column];
            dom_button_set(tree, nodes.cells[column], {.label = to_u32string(choice && choice->mode == player_game_control_mode::walker ? "Walk" : k_columns[column].title), .on_click = [this, choice] { selection = choice; }, .wz_selected = choice == active, .wz_hidden = !choice});
        }
    }

    std::string groups;
    for (const auto& line : group_sim_lines(snapshot))
        groups += (groups.empty() ? "" : "\n") + line;
    if (auto* p_groups = tree.get(m_groups))
        p_groups->text = to_u32string(groups);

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
    nodes.name  = text(tree.create_box(k_beside_button, nodes.line), tree, "");
    for (size_t column = 0; column < k_columns.size(); ++column)
        nodes.cells[column] = dom_button(tree, nodes.line, {.wz_hidden = true}, cell_style(column));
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
    m_create_vessel = m_create_character = m_create_crate = m_remove_crate = m_fill_crate = {};
    if (m_can_create_vessel) {
        const auto create  = dom_row(tree, m_panel);
        m_create_vessel    = dom_button(tree, create, {}, {.flex_grow = 1});
        m_create_character = dom_button(tree, create, {}, {.flex_grow = 1});
        const auto crates  = dom_row(tree, m_panel);
        m_create_crate     = dom_button(tree, crates, {}, {.flex_grow = 1});
        m_remove_crate     = dom_button(tree, crates, {}, {.flex_grow = 1});
        m_fill_crate       = dom_button(tree, m_panel, {});
    }
    // The header leaves room for the list's scroll bar so its titles stay over their columns.
    const auto header = dom_row(tree, m_panel, {.padding_right = ui_theme::k_gap + ui_theme::k_scroll_width});
    text(tree.create_box({.flex_grow = 1}, header), tree, "Asset", {}, ui_theme::k_text_muted);
    for (size_t column = 0; column < k_columns.size(); ++column) {
        auto style         = cell_style(column);
        style.padding_left = ui_theme::k_button_padding_x;
        text(tree.create_box(style, header), tree, k_columns[column].title, {}, ui_theme::k_text_muted);
    }
    m_list.create(tree, m_panel, {.flex_grow = 1});
    tree.get(m_list.content())->style.gap = ui_theme::k_gap;
    m_empty                               = text(m_list.content(), tree, "", {.position = glm::vec2{}}, ui_theme::k_text_muted);
    text(m_panel, tree, "Simulation groups (in N: carried by vessel N)", {}, ui_theme::k_text_muted);
    m_groups = text(m_panel, tree, "");
    m_window.layout(tree, extent);
}
