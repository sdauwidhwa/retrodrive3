#pragma once

#include "ui/dom_node.hpp"
#include <limits>


namespace dom_hit_test_detail {

inline auto wz_contains(const dom_node& node, glm::vec2 point) -> bool {
    return point.x >= node.computed_position.x && point.x < node.computed_position.x + node.computed_size.x &&
           point.y >= node.computed_position.y && point.y < node.computed_position.y + node.computed_size.y;
}

} // namespace dom_hit_test_detail

// Walks the laid-out tree for the node containing `point` that is drawn in front: the largest
// computed_depth, as the depth test decides drawing, so a window stacked in front takes the point
// wherever it sits in the tree. Of equal depths the later-added wins. A node is reached only through
// ancestors containing the point. Returns an invalid handle if nothing (not even the root) contains
// the point. Every node is hit-testable in this v1 — a
// decorative-but-unclickable opt-out (pointer-events: none, in CSS terms) is a natural small
// follow-up once something actually needs it, not built now.
inline auto hit_test(const dom_tree& tree, handle_dom_node root, glm::vec2 point) -> handle_dom_node {
    const dom_node* p_node = tree.get(root);
    if (!p_node || !dom_hit_test_detail::wz_contains(*p_node, point))
        return {};

    handle_dom_node best = root;
    float           front{-std::numeric_limits<float>::infinity()};
    for (auto it = p_node->v_children.rbegin(); it != p_node->v_children.rend(); ++it) {
        const handle_dom_node hit = hit_test(tree, *it, point);
        if (const dom_node* p_hit = tree.get(hit); p_hit && p_hit->computed_depth > front) {
            best  = hit;
            front = p_hit->computed_depth;
        }
    }
    return best;
}
