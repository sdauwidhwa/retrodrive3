#pragma once

#include "gameplay/client_state.hpp"
#include "ui/dom_node.hpp"

// Marks world objects on the screen, through terrain, below the windows (docs/main.md#markers).
class marker_overlay {
public:
    // Lays out its own nodes, so call it once the camera has moved for the frame.
    auto prepare(dom_tree& tree, handle_dom_node parent, const client_state& client, glm::vec2 extent, const graphics::unifont_atlas& atlas) -> void;
    auto hide(dom_tree& tree) -> void;

private:
    handle_dom_node              m_root;
    std::vector<handle_dom_node> m_labels;
};
