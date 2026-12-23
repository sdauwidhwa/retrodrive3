#pragma once

#include "gameplay/game_commands.hpp"
#include "gameplay/world_game_rules.hpp"
#include "ui/dom_interaction.hpp"
#include "ui/dom_scroll_view.hpp"
#include "ui/floating_window.hpp"

// The player's faction, invitations, other players and the stance toward every other faction. The
// content is rebuilt when the roster changes; a button press leaves its command in `command`.
class factions_window {
public:
    bool                        open{};
    std::optional<game_command> command;

    auto prepare(dom_tree& tree, handle_dom_node parent, const faction_roster& roster, player_id player, const world_game_rules& rules, glm::vec2 extent, dom_interaction_state& interaction) -> void;
    // Removes the window from the tree while closed.
    auto hide(dom_tree& tree, dom_interaction_state& interaction) -> void;
    auto window() const -> const floating_window& { return m_window; }

private:
    auto rebuild(dom_tree& tree, handle_dom_node parent, const faction_roster& roster, player_id player, const world_game_rules& rules, glm::vec2 extent, dom_interaction_state& interaction) -> void;

    floating_window m_window;
    dom_scroll_view m_list;
    uint64_t        m_revision{};
};
