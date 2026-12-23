#include "ui/factions_window.hpp"
#include "ui/dom_widgets.hpp"

namespace {
auto text(dom_tree& tree, handle_dom_node parent, std::string_view value, glm::vec4 color = ui_theme::k_text) -> handle_dom_node {
    return tree.create_text(to_u32string(value), {.color = color}, {}, parent);
}
auto heading(dom_tree& tree, handle_dom_node parent, std::string_view value) -> void {
    tree.create_text(to_u32string(value), {.color = ui_theme::k_text_muted}, {.padding_top = ui_theme::k_gap}, parent);
}
}

auto factions_window::prepare(dom_tree& tree, handle_dom_node parent, const faction_roster& roster, player_id player, const world_game_rules& rules, glm::vec2 extent, dom_interaction_state& interaction) -> void {
    if (m_window.bounds.size == glm::vec2{}) {
        m_window.bounds = {
            {std::max(16.0f, (extent.x - 460) / 2 + 40), 80             },
            {460,            std::min(600.0f,            extent.y - 140)}
        };
        m_window.minimum = {380, 260};
    }
    if (!interaction.wz_dragging())
        m_window.cancel_drag();
    if (!tree.get(m_window.frame())) {
        m_window.raise();
        m_revision = 0;
    }
    if (roster.revision != m_revision)
        rebuild(tree, parent, roster, player, rules, extent, interaction);
    m_window.layout(tree, extent);
}

auto factions_window::hide(dom_tree& tree, dom_interaction_state& interaction) -> void {
    if (!tree.get(m_window.frame()))
        return;
    interaction.reset(tree);
    tree.destroy(m_window.frame());
    m_window.cancel_drag();
}

auto factions_window::rebuild(dom_tree& tree, handle_dom_node parent, const faction_roster& roster, player_id player, const world_game_rules& rules, glm::vec2 extent, dom_interaction_state& interaction) -> void {
    interaction.reset(tree);
    tree.destroy(m_window.frame());
    m_window.cancel_drag();
    m_revision = roster.revision;
    m_window.create(tree, parent, U"Factions", std::nullopt, {.on_close = [this] { open = false; }});
    const auto panel = dom_panel(tree, m_window.content(), {.flex_grow = 1});
    m_list.create(tree, panel, {.flex_grow = 1});
    const auto list           = m_list.content();
    tree.get(list)->style.gap = ui_theme::k_gap;

    const auto* p_me   = find_faction_player(roster, player);
    const auto* p_mine = p_me ? find_faction(roster, p_me->faction) : nullptr;
    if (!p_me || !p_mine) {
        text(tree, list, "Waiting for the server's factions.", ui_theme::k_text_muted);
        m_window.layout(tree, extent);
        return;
    }
    const auto mine = p_mine->id;

    text(tree, list, fmt::format("Your faction: {}", p_mine->name));
    size_t members{};
    for (const auto& other : roster.players)
        if (other.faction == mine) {
            ++members;
            dom_caption(tree, dom_row(tree, list), fmt::format("{}{}", other.profile, other.wz_connected ? "" : " (away)"), other.id == player ? ui_theme::k_text : ui_theme::k_text_muted);
        }
    dom_button(tree, list, {.label = U"Leave faction", .on_click = [this] { command = leave_faction_command{}; }, .wz_enabled = members > 1}, dom_fit());

    std::vector<const faction_invitation*> received;
    for (const auto& invitation : roster.invitations)
        if (invitation.player == player)
            received.push_back(&invitation);
    if (!received.empty()) {
        heading(tree, list, "Invitations");
        for (const auto* p_invitation : received) {
            const auto row = dom_row(tree, list);
            dom_caption(tree, row, faction_name(roster, p_invitation->faction), ui_theme::k_text);
            dom_button(tree, row, {.label = U"Join", .on_click = [this, faction = p_invitation->faction] { command = accept_faction_invitation_command{faction}; }}, dom_fit());
        }
    }

    heading(tree, list, "Other players");
    bool wz_any_player{};
    for (const auto& other : roster.players) {
        if (other.faction == mine)
            continue;
        wz_any_player       = true;
        const bool wz_asked = std::ranges::contains(roster.invitations, faction_invitation{mine, other.id});
        const auto row      = dom_row(tree, list);
        dom_caption(tree, row, fmt::format("{} · {}{}", other.profile, faction_name(roster, other.faction), other.wz_connected ? "" : " (away)"), ui_theme::k_text);
        dom_button(tree, row, {.label = wz_asked ? U"Invited" : U"Invite", .on_click = [this, id = other.id] { command = invite_to_faction_command{id}; }, .wz_enabled = !wz_asked}, dom_fit());
    }
    if (!wz_any_player)
        text(tree, list, "No one else has joined this world.", ui_theme::k_text_muted);

    heading(tree, list, rules.wz_player_versus_player ? "Stances (player versus player allowed)" : "Stances (player versus player off: no hostility between player factions)");
    for (const auto& faction : roster.factions) {
        if (faction.id == mine)
            continue;
        const auto yours  = stance_toward(*p_mine, faction.id);
        const auto theirs = stance_toward(faction, mine);
        text(tree, list, fmt::format("{}{} · their stance: {}", faction.name, faction.wz_npc ? " (NPC)" : "", faction_stance_name(theirs)));
        const auto row = dom_row(tree, list);
        for (const auto stance : {faction_stance::neutral, faction_stance::allied, faction_stance::hostile}) {
            const bool wz_allowed = stance != faction_stance::hostile || faction.wz_npc || rules.wz_player_versus_player;
            dom_button(tree, row, {.label = to_u32string(faction_stance_name(stance)), .on_click = [this, id = faction.id, stance] { command = set_faction_stance_command{id, stance}; }, .wz_selected = yours == stance, .wz_enabled = wz_allowed}, {.flex_grow = 1});
        }
    }
    text(tree, list, "Allied factions may use the stations of your faction's vessels.", ui_theme::k_text_muted);
    m_window.layout(tree, extent);
}
