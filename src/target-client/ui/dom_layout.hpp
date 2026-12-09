#pragma once

#include "ui/dom_node.hpp"
#include "ui/dom_text_layout.hpp"


namespace dom_layout_detail {

struct child_metrics {
    handle_dom_node handle{};
    dom_node*       p_node{nullptr};
    float           resolved_width{0.0f};
    float           resolved_height{0.0f};
};

// Resolves `handle`'s own computed_position/computed_size (recursing into its children first, so
// a box's auto-height can be derived from them), and returns the height it resolved to — the one
// piece of information the *caller* (this box's parent) still needs after handing width down,
// since height flows the other direction (bottom-up) in this two-pass model. `origin` is this
// node's top-left in the same screen-pixel space pipeline_simple already draws in;
// `resolved_width` is what the parent already decided this node's outer width is (via width_mode
// for a column parent, or flex distribution for a row parent — see layout_tree's own comment).
// `depth` is the parent's own computed_depth plus 1.0 (see dom_node::computed_depth) — every
// level of nesting adds 1.0 before this node's own style.depth_offset is applied on top.
inline auto layout_node(dom_tree& tree, handle_dom_node handle, glm::vec2 origin, float resolved_width, float depth, const graphics::unifont_atlas& atlas)
    -> float {
    dom_node* p_node = tree.get(handle);
    if (!p_node)
        return 0.0f;

    p_node->computed_position = origin;
    p_node->computed_size.x   = resolved_width;
    p_node->computed_depth    = depth + p_node->style.depth_offset;

    if (p_node->kind == dom_node_kind::text) {
        p_node->v_computed_lines = wrap_text(p_node->text, resolved_width, atlas, p_node->text_style.glyph_height);

        const float height      = static_cast<float>(p_node->v_computed_lines.size()) * p_node->text_style.glyph_height;
        p_node->computed_size.y = height;
        return height;
    }

    // Box: resolve the content area, lay out children into it, then derive this box's own height
    // (or use its fixed height, if set — either way, this is the one thing height_mode=fixed vs.
    // auto_size actually changes for a box; width was already decided by the caller).
    const dom_style& style         = p_node->style;
    const float      content_width = std::max(0.0f, resolved_width - style.padding_left - style.padding_right);
    const glm::vec2  content_origin{origin.x + style.padding_left, origin.y + style.padding_top};

    std::vector<child_metrics> children;
    children.reserve(p_node->v_children.size());
    for (handle_dom_node child_handle : p_node->v_children) {
        dom_node* child = tree.get(child_handle);
        if (!child)
            continue;
        if (child->style.position) {
            const auto width = child->style.width_mode == dom_size_mode::fixed ? child->style.width : content_width;
            layout_node(tree, child_handle, content_origin + *child->style.position, width, depth + 1, atlas);
        } else {
            children.push_back({.handle = child_handle, .p_node = child});
        }
    }

    if (style.stack_direction == dom_stack_direction::row) {
        // Main axis (width): each child's basis is its fixed width, or zero if auto_size — an
        // auto_size row child has nothing else to size itself from in this v1 model (there's no
        // "shrink to content" for boxes, and text-as-a-direct-row-child isn't the primary case
        // this was built for); give it flex_grow if it should actually receive space. Once every
        // basis is known, distribute what's left over (or overflowed) via flex_grow/flex_shrink —
        // see dom_style::flex_grow's own comment for the exact formulas.
        const float total_gap = children.empty() ? 0.0f : style.gap * static_cast<float>(children.size() - 1);
        float       total_basis{total_gap};
        for (auto& child : children) {
            child.resolved_width  = child.p_node->style.width_mode == dom_size_mode::fixed ? child.p_node->style.width : 0.0f;
            total_basis          += child.resolved_width;
        }

        const float remaining = content_width - total_basis;
        if (remaining > 0.0f) {
            float total_grow{0.0f};
            for (const auto& child : children)
                total_grow += child.p_node->style.flex_grow;
            if (total_grow > 0.0f) {
                for (auto& child : children)
                    child.resolved_width += remaining * (child.p_node->style.flex_grow / total_grow);
            }
        } else if (remaining < 0.0f) {
            float total_shrink_weighted{0.0f};
            for (const auto& child : children)
                total_shrink_weighted += child.p_node->style.flex_shrink * child.resolved_width;
            if (total_shrink_weighted > 0.0f) {
                for (auto& child : children) {
                    const float weight   = child.p_node->style.flex_shrink * child.resolved_width;
                    child.resolved_width = std::max(0.0f, child.resolved_width + remaining * (weight / total_shrink_weighted));
                }
            }
        }

        // Cross axis (height): each child is measured independently at its own resolved width;
        // this box's own auto-height is the tallest child (align-items: flex-start — every child
        // sits at the top of the content box, no vertical centering in this v1 model).
        float cursor_x{content_origin.x};
        float max_height{0.0f};
        for (auto& child : children) {
            child.resolved_height =
                layout_node(tree, child.handle, glm::vec2{cursor_x, content_origin.y}, child.resolved_width, depth + 1.0f, atlas);
            max_height  = std::max(max_height, child.resolved_height);
            cursor_x   += child.resolved_width + style.gap;
        }

        const float own_height =
            style.height_mode == dom_size_mode::fixed ? style.height : max_height + style.padding_top + style.padding_bottom;
        p_node->computed_size.y = own_height;
        return own_height;
    }

    // Column: main axis is height (children stacked top-to-bottom, summed + gaps); cross axis is
    // width — each child independently resolves auto_size to the full content width, or its own
    // fixed value (left-aligned if narrower; no horizontal centering in this v1 model).
    float cursor_y{content_origin.y};
    float total_height{0.0f};
    for (std::size_t i = 0; i < children.size(); ++i) {
        child_metrics& child = children[i];
        child.resolved_width = child.p_node->style.width_mode == dom_size_mode::fixed ? child.p_node->style.width : content_width;
        child.resolved_height =
            layout_node(tree, child.handle, glm::vec2{content_origin.x, cursor_y}, child.resolved_width, depth + 1.0f, atlas);
        cursor_y     += child.resolved_height + style.gap;
        total_height += child.resolved_height + (i + 1 < children.size() ? style.gap : 0.0f);
    }

    const float own_height =
        style.height_mode == dom_size_mode::fixed ? style.height : total_height + style.padding_top + style.padding_bottom;
    p_node->computed_size.y = own_height;
    return own_height;
}

} // namespace dom_layout_detail

// Resolves the whole tree's computed_position/computed_size (and, for text nodes,
// v_computed_line_starts) against available_size (the root's content area — typically the
// window's current extent). Always a full top-down/bottom-up pass over every node, never
// incremental — this engine's UI scale (a handful to a few dozen nodes) doesn't justify
// dirty-flagging yet, the same reasoning client_game_object_registry::tick() gives for always
// recomputing every object's object_to_anchor transform from scratch rather than dirty-tracking.
inline auto layout_tree(dom_tree& tree, handle_dom_node root, glm::vec2 available_size, const graphics::unifont_atlas& atlas) -> void {
    const dom_node* p_root = tree.get(root);
    if (!p_root)
        return;

    const float resolved_width = p_root->style.width_mode == dom_size_mode::fixed ? p_root->style.width : available_size.x;
    dom_layout_detail::layout_node(tree, root, glm::vec2{0.0f, 0.0f}, resolved_width, 0.0f, atlas);
}
