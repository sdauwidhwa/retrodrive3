#pragma once

#include "gameplay/client_state.hpp"
#include "ui/dom_interaction.hpp"
#include "ui/dom_scroll_view.hpp"
#include "ui/floating_window.hpp"
#include "ui/inspector_rows.hpp"

struct inspected_item {
    item_id item{};
    auto    operator==(const inspected_item&) const -> bool = default;
};
using inspected_object = std::variant<hovered_vessel_part, hovered_character_walker, hovered_faction_monolith, inspected_item>;

// The object inspector (docs/roadmap.md#object-inspector): every state field of one object, live
// from the displayed snapshot, and every property from its data records. Inspecting another object
// replaces it. Values change in place; the rows are rebuilt when fields appear, vanish or are
// expanded or collapsed.
class inspector_window {
public:
    std::optional<inspected_object> target; // Closed while empty.

    auto prepare(dom_tree& tree, handle_dom_node parent, const client_state& client, glm::vec2 extent, dom_interaction_state& interaction) -> void;
    // Removes the window from the tree while closed.
    auto hide(dom_tree& tree, dom_interaction_state& interaction) -> void;
    auto window() const -> const floating_window& { return m_window; }

private:
    auto rebuild(dom_tree& tree, handle_dom_node parent, std::string_view title, glm::vec2 extent, dom_interaction_state& interaction) -> void;

    floating_window                 m_window;
    dom_scroll_view                 m_view;
    std::set<std::string>           m_toggled; // Rows whose collapsed state differs from the default, by path.
    std::vector<inspector_row>      m_rows;    // As shown.
    std::vector<handle_dom_node>    m_v_values;
    std::optional<inspected_object> m_shown;
    std::string                     m_title;
    bool                            m_wz_dirty{};
};
