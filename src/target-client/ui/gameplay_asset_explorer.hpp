#pragma once

#include "gameplay/gameplay_focus.hpp"
#include "ui/dom_interaction.hpp"

// Rebuild only when choices or pages change. A moving vessel keeps its button and keyboard focus.
class gameplay_asset_explorer {
public:
    dom_tree                      tree;
    bool                          open{}, create_requested{};
    std::optional<gameplay_focus> selection;

    auto prepare(player_game_control_mode_allowed allowed_control_modes, uint64_t player, std::span<const vessel_state> vessels, gameplay_focus active, glm::vec2 extent, dom_interaction_state& interaction) -> void;
    auto highlight_buttons() -> void;

private:
    std::vector<gameplay_focus>  m_choices;
    std::vector<handle_dom_node> m_buttons;
    gameplay_focus               m_active;
    size_t                       m_page{}, m_drawn_page{}, m_rows{};
    bool                         m_has_vessels{};
    handle_dom_node              m_panel;
};
