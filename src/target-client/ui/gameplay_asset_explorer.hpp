#pragma once

#include "gameplay/gameplay_focus.hpp"
#include "gameplay/world_engine_settings.hpp"
#include "ui/dom_interaction.hpp"
#include "ui/dom_scroll_view.hpp"
#include "ui/floating_window.hpp"
#include <set>

// A window in the host's tree: the vessels and characters in one list, or in folders by the
// simulation groups they are in. Rebuilds only when the views or the create row change; rows are
// added and removed as assets come and go. Other changes update nodes in place, so buttons
// keep hover and keyboard focus.
class gameplay_asset_explorer {
public:
    bool                          open{}, create_character_requested{};
    std::optional<gameplay_focus> selection;
    std::optional<gameplay_asset> mark_toggled;

    auto prepare(dom_tree& tree, handle_dom_node parent, player_game_control_mode_allowed allowed_control_modes, const world_engine_settings& engine, uint64_t player, const vessel_snapshot& snapshot, gameplay_focus active, const std::set<gameplay_asset>& marked, glm::vec2 extent, dom_interaction_state& interaction) -> void;
    // Removes the window from the tree while closed.
    auto hide(dom_tree& tree, dom_interaction_state& interaction) -> void;
    auto window() const -> const floating_window& { return m_window; }

private:
    struct list_row {
        std::string                   name;
        size_t                        depth{};
        std::string                   folder; // Its fold key; empty for an asset.
        std::optional<gameplay_asset> asset;
        std::optional<gameplay_focus> walk;
    };
    struct row_nodes {
        handle_dom_node line, label, name, mark, walk;
    };

    auto rebuild(handle_dom_node parent, glm::vec2 extent, dom_interaction_state& interaction) -> void;
    auto add_row() -> void;
    // Puts the assets, in the snapshot's order, under their simulation groups.
    auto grouped(const vessel_snapshot& snapshot, std::vector<list_row> assets) const -> std::vector<list_row>;

    dom_tree*                    m_p_tree{};
    floating_window              m_window;
    dom_scroll_view              m_list;
    std::vector<gameplay_focus>  m_views;
    std::vector<list_row>        m_list_rows;
    bool                         m_wz_groups_shown{};
    std::set<std::string>        m_folded;
    std::optional<bool>          m_can_create_character; // Empty when characters cannot be created.
    bool                         m_wz_create_here{};     // At the debug free camera rather than the world spawn.
    std::vector<handle_dom_node> m_view_buttons;
    std::vector<row_nodes>       m_rows;
    handle_dom_node              m_panel, m_current, m_create_character, m_empty, m_show_groups;
};
