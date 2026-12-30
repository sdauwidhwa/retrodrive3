#pragma once

#include "gameplay/character_walker.hpp"
#include "ui/dom_node.hpp"

// The focused character's quick items 1 to 9 along the bottom of the view, with what each hand
// holds (docs/inventory.md#holding).
class quick_bar {
public:
    // Hidden without quick items.
    auto prepare(dom_tree& tree, handle_dom_node parent, const character_walker_state* p_walker, glm::vec2 extent) -> void;
    auto hide(dom_tree& tree) -> void;
    // Left and top edges while shown, from the last layout.
    auto top_left(const dom_tree& tree) const -> std::optional<glm::vec2>;

private:
    static constexpr float k_slot_width = 120, k_margin = 20;
    handle_dom_node        m_root;
    std::string            m_shown;
};
