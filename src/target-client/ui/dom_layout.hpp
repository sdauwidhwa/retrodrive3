#pragma once

#include "ui/dom_node.hpp"
#include "ui/dom_text_layout.hpp"
#include <cmath>
#include <limits>
#include <optional>


namespace dom_layout_detail {

struct child_metrics {
    handle_dom_node handle{};
    dom_node*       p_node{nullptr};
    float           resolved_width{0.0f};
    float           resolved_height{0.0f};
};

inline auto content_width(const dom_tree& tree, handle_dom_node handle, const graphics::unifont_atlas& atlas) -> float {
    const dom_node* p_node = tree.get(handle);
    if (!p_node)
        return 0.0f;
    if (p_node->kind == dom_node_kind::text) {
        float widest{}, line{};
        for (const char32_t codepoint : p_node->text) {
            line   = codepoint == U'\n' ? 0.0f : line + dom_text_layout_detail::glyph_width(codepoint, atlas, p_node->text_style.glyph_height);
            widest = std::max(widest, line);
        }
        return widest;
    }
    const dom_style& style = p_node->style;
    if (style.width_mode == dom_size_mode::fixed)
        return style.width;
    float width{}, flow{};
    for (const handle_dom_node child : p_node->v_children) {
        const dom_node* p_child = tree.get(child);
        if (!p_child || p_child->style.position)
            continue;
        const float child_width = content_width(tree, child, atlas);
        if (style.stack_direction == dom_stack_direction::row)
            width += child_width + (flow++ ? style.gap : 0.0f);
        else
            width = std::max(width, child_width);
    }
    return width + style.padding_left + style.padding_right;
}

inline auto shift_subtree(dom_tree& tree, handle_dom_node handle, glm::vec2 delta) -> void {
    dom_node* p_node = tree.get(handle);
    if (!p_node || delta == glm::vec2{})
        return;
    p_node->computed_position += delta;
    for (const handle_dom_node child : p_node->v_children)
        shift_subtree(tree, child, delta);
}

inline auto run_layout_hooks(dom_tree& tree, handle_dom_node handle) -> void {
    const dom_node* p_node = tree.get(handle);
    if (!p_node)
        return;
    if (p_node->on_layout)
        p_node->on_layout();
    for (const handle_dom_node child : p_node->v_children)
        run_layout_hooks(tree, child);
}

inline auto resolve_width(const dom_tree& tree, handle_dom_node handle, float available, const graphics::unifont_atlas& atlas) -> float {
    const dom_style& style = tree.get(handle)->style;
    switch (style.width_mode) {
    case dom_size_mode::fixed:
        return style.width;
    case dom_size_mode::fit:
        return std::min(available, content_width(tree, handle, atlas));
    default:
        return available;
    }
}

// Resolves `handle`'s own computed_position/computed_size (recursing into its children first, so
// a box's auto-height can be derived from them), and returns the height it resolved to — the one
// piece of information the *caller* (this box's parent) still needs after handing width down,
// since height flows the other direction (bottom-up) in this two-pass model. `origin` is this
// node's top-left in the same screen-pixel space pipeline_simple already draws in;
// `resolved_width` is what the parent already decided this node's outer width is (via width_mode
// for a column parent, or flex distribution for a row parent — see layout_tree's own comment).
// `depth` is the parent's own computed_depth plus 1.0 (see dom_node::computed_depth) — every
// level of nesting adds 1.0 before this node's own style.depth_offset is applied on top.
// `forced_height` is the height a parent hands an auto-height box: a growing column child or a
// stretched row child.
inline auto layout_node(dom_tree& tree, handle_dom_node handle, glm::vec2 origin, float resolved_width, float depth, const graphics::unifont_atlas& atlas, std::optional<float> forced_height = {})
    -> float {
    dom_node* p_node = tree.get(handle);
    if (!p_node)
        return 0.0f;

    p_node->computed_position = origin;
    p_node->computed_size.x   = resolved_width;
    p_node->computed_depth    = depth + p_node->style.depth_offset;
    const float child_depth   = p_node->computed_depth + 1.0f;

    if (p_node->kind == dom_node_kind::text) {
        p_node->v_computed_lines = wrap_text(p_node->text, resolved_width, atlas, p_node->text_style.glyph_height);

        const float height      = static_cast<float>(p_node->v_computed_lines.size()) * p_node->text_style.glyph_height;
        p_node->computed_size.y = height;
        return height;
    }

    // Box: resolve the content area, lay out children into it, then derive this box's own height
    // (or use its fixed height, if set — either way, this is the one thing height_mode=fixed vs.
    // auto_size actually changes for a box; width was already decided by the caller).
    const dom_style&           style         = p_node->style;
    const float                content_width = std::max(0.0f, resolved_width - style.padding_left - style.padding_right);
    const glm::vec2            content_origin{origin.x + style.padding_left, origin.y + style.padding_top};
    const std::optional<float> known_height = style.height_mode == dom_size_mode::fixed ? std::optional{style.height} : forced_height;

    std::vector<child_metrics> children;
    children.reserve(p_node->v_children.size());
    for (handle_dom_node child_handle : p_node->v_children) {
        dom_node* child = tree.get(child_handle);
        if (!child)
            continue;
        if (child->style.position) {
            layout_node(tree, child_handle, content_origin + *child->style.position, resolve_width(tree, child_handle, content_width, atlas), child_depth, atlas);
        } else {
            children.push_back({.handle = child_handle, .p_node = child});
        }
    }
    const float flow_gap = children.empty() ? 0.0f : style.gap * static_cast<float>(children.size() - 1);

    if (style.stack_direction == dom_stack_direction::row) {
        // Main axis (width): each child's basis is its fixed or fit width, or zero if auto_size;
        // give an auto_size child flex_grow if it should actually receive space. Once every
        // basis is known, distribute what's left over (or overflowed) via flex_grow/flex_shrink —
        // see dom_style::flex_grow's own comment for the exact formulas.
        float total_basis{flow_gap};
        for (auto& child : children) {
            const bool wz_auto    = child.p_node->style.width_mode == dom_size_mode::auto_size;
            child.resolved_width  = wz_auto ? 0.0f : resolve_width(tree, child.handle, std::numeric_limits<float>::infinity(), atlas);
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

        // Whole-pixel edges keep bitmap glyphs crisp; rounding the running edge keeps the total.
        float edge{}, rounded_edge{};
        for (auto& child : children) {
            edge                 += child.resolved_width;
            const float next      = std::round(edge);
            child.resolved_width  = next - rounded_edge;
            rounded_edge          = next;
        }

        // Cross axis (height): children sit at the top of the content box. A row of known height
        // stretches its auto-height children to fill it; otherwise it is as tall as its tallest child.
        const auto stretch = known_height ? std::optional{std::max(0.0f, *known_height - style.padding_top - style.padding_bottom)} : std::nullopt;
        float      cursor_x{content_origin.x};
        float      max_height{0.0f};
        for (auto& child : children) {
            const auto forced      = child.p_node->style.height_mode == dom_size_mode::auto_size ? stretch : std::nullopt;
            child.resolved_height  = layout_node(tree, child.handle, glm::vec2{cursor_x, content_origin.y}, child.resolved_width, child_depth, atlas, forced);
            max_height             = std::max(max_height, child.resolved_height);
            cursor_x              += child.resolved_width + style.gap;
        }

        const float own_height  = known_height.value_or(max_height + style.padding_top + style.padding_bottom);
        p_node->computed_size.y = own_height;
        return own_height;
    }

    // Column: main axis is height (children stacked top-to-bottom, summed + gaps); cross axis is
    // width — each child independently resolves auto_size to the full content width, or its own
    // fixed value (left-aligned if narrower; no horizontal centering in this v1 model).
    float total_grow{};
    for (const auto& child : children)
        total_grow += child.p_node->style.flex_grow;
    if (known_height && total_grow > 0.0f) {
        // Like CSS `flex: 1` (zero basis): the other children take their own heights first and the
        // growing ones share what remains of the known height, on whole-pixel edges.
        float used{flow_gap};
        for (auto& child : children) {
            child.resolved_width = resolve_width(tree, child.handle, content_width, atlas);
            if (child.p_node->style.flex_grow <= 0.0f)
                used += child.resolved_height = layout_node(tree, child.handle, content_origin, child.resolved_width, child_depth, atlas);
        }
        const float remaining = std::max(0.0f, *known_height - style.padding_top - style.padding_bottom - used);
        float       cursor_y{content_origin.y}, edge{}, rounded_edge{};
        for (auto& child : children) {
            if (child.p_node->style.flex_grow > 0.0f) {
                edge                  += remaining * child.p_node->style.flex_grow / total_grow;
                const float next       = std::round(edge);
                child.resolved_height  = layout_node(tree, child.handle, glm::vec2{content_origin.x, cursor_y}, child.resolved_width, child_depth, atlas, next - rounded_edge);
                rounded_edge           = next;
            } else {
                shift_subtree(tree, child.handle, glm::vec2{0.0f, cursor_y - content_origin.y});
            }
            cursor_y += child.resolved_height + style.gap;
        }
        p_node->computed_size.y = *known_height;
        return *known_height;
    }

    float cursor_y{content_origin.y};
    float total_height{0.0f};
    for (std::size_t i = 0; i < children.size(); ++i) {
        child_metrics& child = children[i];
        child.resolved_width = resolve_width(tree, child.handle, content_width, atlas);
        child.resolved_height =
            layout_node(tree, child.handle, glm::vec2{content_origin.x, cursor_y}, child.resolved_width, child_depth, atlas);
        cursor_y     += child.resolved_height + style.gap;
        total_height += child.resolved_height + (i + 1 < children.size() ? style.gap : 0.0f);
    }

    const float own_height  = known_height.value_or(total_height + style.padding_top + style.padding_bottom);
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

    dom_layout_detail::layout_node(tree, root, glm::vec2{0.0f, 0.0f}, dom_layout_detail::resolve_width(tree, root, available_size.x, atlas), 0.0f, atlas);
    dom_layout_detail::run_layout_hooks(tree, root);
}
