#pragma once

#include "gameplay/gameplay_focus.hpp"
#include "gameplay/world_engine_settings.hpp"
#include "ui/dom_interaction.hpp"
#include "ui/dom_scroll_view.hpp"
#include "ui/floating_window.hpp"

// A window in the host's tree. Rebuilds only when the views or the create row change; asset rows
// are added and removed as assets come and go. Other changes update nodes in place, so buttons
// keep hover and keyboard focus.
class gameplay_asset_explorer {
public:
    bool                          open{}, create_requested{}, create_character_requested{}, create_crate_requested{}, remove_crate_requested{}, fill_crate_requested{};
    std::optional<gameplay_focus> selection;

    auto prepare(dom_tree& tree, handle_dom_node parent, player_game_control_mode_allowed allowed_control_modes, const world_engine_settings& engine, uint64_t player, const vessel_snapshot& snapshot, gameplay_focus active, glm::vec2 extent, dom_interaction_state& interaction) -> void;
    // Removes the window from the tree while closed.
    auto hide(dom_tree& tree, dom_interaction_state& interaction) -> void;
    auto window() const -> const floating_window& { return m_window; }

private:
    struct asset_row {
        std::string                                  name;
        std::array<std::optional<gameplay_focus>, 3> cells; // Control, build, observe.
    };
    struct row_nodes {
        handle_dom_node                line, name;
        std::array<handle_dom_node, 3> cells;
    };

    auto rebuild(handle_dom_node parent, glm::vec2 extent, dom_interaction_state& interaction) -> void;
    auto add_row() -> void;

    dom_tree*                    m_p_tree{};
    floating_window              m_window;
    dom_scroll_view              m_list;
    std::vector<gameplay_focus>  m_views;
    std::vector<asset_row>       m_asset_rows;
    std::optional<bool>          m_can_create_vessel, m_can_create_character; // Empty when spectator construction is disabled.
    size_t                       m_crates{};
    std::vector<handle_dom_node> m_view_buttons;
    std::vector<row_nodes>       m_rows;
    handle_dom_node              m_panel, m_current, m_create_vessel, m_create_character, m_create_crate, m_remove_crate, m_fill_crate, m_empty, m_groups;
};
