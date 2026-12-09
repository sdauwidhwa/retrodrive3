#include "ui/gameplay_asset_explorer.hpp"
#include <cmath>

namespace {
constexpr dom_text_style explorer_text{.glyph_height = static_cast<float>(graphics::unifont_atlas::k_cell_size), .warn_fractional_glyphs = true};

auto label(std::string_view value) -> std::u32string { return {value.begin(), value.end()}; }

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
            for (auto line : {member_line("Vessels", snapshot.vessels, physics.id), member_line("Characters", snapshot.character_walkers, physics.id)})
                if (!line.empty())
                    lines.push_back(std::move(line));
        }
    }
    return lines;
}
}

auto gameplay_asset_explorer::prepare(player_game_control_mode_allowed allowed_control_modes, uint64_t player, const vessel_snapshot& snapshot, gameplay_focus active, glm::vec2 extent, dom_interaction_state& interaction) -> void {
    const auto&                 vessels = snapshot.vessels;
    std::vector<gameplay_focus> choices;
    if (allowed_control_modes.spectator)
        choices.push_back({player_game_control_mode::spectator});
    if (allowed_control_modes.rts)
        choices.push_back({player_game_control_mode::rts});
    if (choices.empty())
        choices.push_back({player_game_control_mode::fixed});
    const auto views = choices.size();
    for (const auto& vessel : vessels) {
        if (allowed_control_modes.may_pilot(player, vessel.owner))
            choices.push_back({player_game_control_mode::pilot, vessel.id});
        if (allowed_control_modes.spectator && player == vessel.owner)
            choices.push_back({player_game_control_mode::build, vessel.id});
        if (allowed_control_modes.spectator)
            choices.push_back({player_game_control_mode::spectator, vessel.id});
    }
    for (const auto& walker : snapshot.character_walkers)
        if (allowed_control_modes.may_pilot(player, walker.owner))
            choices.push_back({.mode = player_game_control_mode::walker, .character = walker.id});

    auto         lines      = group_sim_lines(snapshot);
    const bool   has_assets = !vessels.empty() || !snapshot.character_walkers.empty();
    const size_t rows       = static_cast<size_t>(std::clamp((extent.y - 335.0f - 20.0f * static_cast<float>(lines.size())) / 40.0f, 1.0f, 8.0f));
    const size_t pages      = std::max(size_t{1}, (choices.size() - views + rows - 1) / rows);
    m_page                  = std::min(m_page, pages - 1);
    // The pagination row splits its spare width between two buttons on middle pages.
    const float width       = std::clamp(2.0f * std::floor((extent.x - 32.0f) / 2.0f), 1.0f, 360.0f);
    if (m_panel)
        tree.get(m_panel)->style.width = width;
    if (m_panel && choices == m_choices && m_active == active && m_drawn_page == m_page && m_rows == rows && m_has_assets == has_assets && m_group_sim_lines == lines)
        return;

    interaction.reset(tree);
    tree.clear();
    m_choices         = std::move(choices);
    m_group_sim_lines = std::move(lines);
    m_active          = active;
    m_drawn_page      = m_page;
    m_rows            = rows;
    m_has_assets      = has_assets;
    m_buttons.clear();
    tree.set_root(tree.create_box({.padding_left = 16, .padding_top = 16}));
    m_panel               = tree.create_box({
                                                .width_mode       = dom_size_mode::fixed,
                                                .width            = width,
                                                .padding_left     = 14,
                                                .padding_right    = 14,
                                                .padding_top      = 12,
                                                .padding_bottom   = 12,
                                                .gap              = 4,
                                                .background_color = {0.06f, 0.09f, 0.13f, 0.96f}
    },
                                            tree.root());
    const auto add_button = [&](handle_dom_node parent, std::string title, std::function<void()> action, bool selected = false) {
        const auto button          = tree.create_box({.padding_left = 8, .padding_right = 8, .padding_top = 4, .padding_bottom = 4, .flex_grow = 1, .wz_focusable = true}, parent);
        tree.get(button)->on_click = std::move(action);
        auto text_style            = explorer_text;
        if (selected)
            text_style.color = {0.45f, 1.0f, 0.82f, 1};
        tree.create_text(label(title), text_style, {}, button);
        m_buttons.push_back(button);
    };
    const auto add_choice = [&](gameplay_focus choice) {
        add_button(m_panel, focus_label(choice), [this, choice] { selection = choice; }, choice == active);
    };
    tree.create_text(U"Gameplay assets", explorer_text, {}, m_panel);
    tree.create_text(label("Current view: " + focus_label(active)), explorer_text, {}, m_panel);
    for (size_t i = 0; i < views; ++i)
        add_choice(m_choices[i]);
    tree.create_text(U"Vessels and characters", explorer_text, {}, m_panel);
    if (active == gameplay_focus{player_game_control_mode::spectator} && allowed_control_modes.spectator) {
        if (std::ranges::find(vessels, player, &vessel_state::owner) == vessels.end())
            add_button(m_panel, "Create vessel here", [this] { create_requested = true; });
        if (std::ranges::find(snapshot.character_walkers, player, &character_walker_state::owner) == snapshot.character_walkers.end())
            add_button(m_panel, "Create character here", [this] { create_character_requested = true; });
    }
    if (m_choices.size() == views)
        tree.create_text(m_has_assets ? U"No accessible vessels or characters" : U"No vessels or characters in session", explorer_text, {}, m_panel);
    const auto begin = views + m_page * rows;
    for (size_t i = begin; i < std::min(begin + rows, m_choices.size()); ++i)
        add_choice(m_choices[i]);
    if (pages > 1) {
        const auto nav = tree.create_box({.stack_direction = dom_stack_direction::row, .gap = 4}, m_panel);
        if (m_page > 0)
            add_button(nav, "Previous", [this] { --m_page; });
        tree.create_text(label(fmt::format("{} / {}", m_page + 1, pages)), explorer_text, {.width_mode = dom_size_mode::fixed, .width = 64}, nav);
        if (m_page + 1 < pages)
            add_button(nav, "Next", [this] { ++m_page; });
    }
    tree.create_text(U"Simulation groups (in N: carried by vessel N)", explorer_text, {}, m_panel);
    for (const auto& line : m_group_sim_lines)
        tree.create_text(label(line), explorer_text, {}, m_panel);
    add_button(m_panel, "Close (Esc)", [this] { open = false; });
    highlight_buttons();
}

auto gameplay_asset_explorer::highlight_buttons() -> void {
    for (const auto handle : m_buttons) {
        auto&      button             = *tree.get(handle);
        const auto hovered            = button.wz_hovered || tree.get(button.v_children.front())->wz_hovered;
        button.style.background_color = (hovered || button.wz_focused) ? glm::vec4{0.18f, 0.34f, 0.42f, 1} : glm::vec4{0.12f, 0.19f, 0.25f, 1};
    }
}
