#pragma once

#include "gameplay/client_state.hpp"
#include "ui/dom_node.hpp"

// The interactions around the focused character, beside the view's centre without a background:
// objects on the left, on their first row, and interactions on the right
// (docs/key_bindings.md#interaction-panel).
class interaction_panel {
public:
    // Hidden while there are no options.
    auto prepare(dom_tree& tree, handle_dom_node parent, const std::vector<interaction_option>& options, std::optional<size_t> selected, glm::vec2 extent) -> void;
    auto hide(dom_tree& tree) -> void;
    auto wz_shown() const -> bool { return !m_shown.empty(); }

private:
    static constexpr float k_object_width = 260, k_label_width = 340, k_column_gap = 16, k_offset = 60;
    handle_dom_node        m_root;
    std::string            m_shown;
};
