#pragma once

#include "engine/ui/dom_node.hpp"

#include <glm/ext/vector_float2.hpp>

namespace dom_hit_test_detail {

inline auto wz_contains(const dom_node& node, glm::vec2 point) -> bool {
    return point.x >= node.computed_position.x && point.x < node.computed_position.x + node.computed_size.x &&
           point.y >= node.computed_position.y && point.y < node.computed_position.y + node.computed_size.y;
}

} // namespace dom_hit_test_detail

// Walks the laid-out tree for the deepest node containing `point`, checking children in reverse
// order — later-added == drawn-on-top == wins on overlap, matching draw order everywhere else in
// this engine (e.g. render_scene's dense pools draw in creation order). Returns an invalid handle
// if nothing (not even the root) contains the point. Every node is hit-testable in this v1 — a
// decorative-but-unclickable opt-out (pointer-events: none, in CSS terms) is a natural small
// follow-up once something actually needs it, not built now.
inline auto hit_test(const dom_tree& tree, handle_dom_node root, glm::vec2 point) -> handle_dom_node {
    const dom_node* p_node = tree.get(root);
    if (!p_node || !dom_hit_test_detail::wz_contains(*p_node, point))
        return {};

    for (auto it = p_node->v_children.rbegin(); it != p_node->v_children.rend(); ++it) {
        const handle_dom_node hit = hit_test(tree, *it, point);
        if (hit.wz_valid())
            return hit;
    }

    return root;
}
