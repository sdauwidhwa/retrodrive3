#pragma once

#include "core/handle_pool.hpp"
#include "ui/dom_text_layout.hpp"
#include "ui/ui_theme.hpp"
#include <functional>
#include <optional>
#include <string_view>

namespace input {
class controls;
}

enum class dom_node_kind : std::uint8_t {
    box,
    text,
};

// width/height sizing, per axis. auto_size follows CSS block-layout defaults: an auto-width box
// fills its parent's resolved content width; an auto-height box sums its laid-out children's
// extents (+ padding). A text node has no size_mode of its own — it always wraps against whatever
// width its containing box resolved to (see dom_layout.hpp), the same way real CSS block text
// works. One consequence: a chain of all-auto-width boxes with no fixed-width/viewport ancestor to
// bottom out at has nothing to wrap text against — an explicit fixed width somewhere up the chain
// is required, same restriction real CSS block layout has.
enum class dom_size_mode : std::uint8_t {
    auto_size,
    fixed,
    fit, // Width only: the content's unwrapped width, capped by the space available.
};

enum class dom_stack_direction : std::uint8_t {
    column, // children stacked top-to-bottom
    row,    // children stacked left-to-right
};

struct dom_style {
    // Absolute placement inside the parent's content area, outside its row or column flow.
    std::optional<glm::vec2> position;

    dom_size_mode        width_mode{dom_size_mode::auto_size};
    float                width{0.0f}; // used only when width_mode == fixed
    std::optional<float> max_width;   // Caps a fit width.

    dom_size_mode height_mode{dom_size_mode::auto_size};
    float         height{0.0f}; // used only when height_mode == fixed

    float padding_left{0.0f};
    float padding_right{0.0f};
    float padding_top{0.0f};
    float padding_bottom{0.0f};

    dom_stack_direction stack_direction{dom_stack_direction::column};
    float               gap{0.0f}; // space between consecutive children along stack_direction

    // Row-direction (main-axis) proportional sizing, single-line CSS-flexbox-style: once every
    // row child's own basis width is resolved, remaining space (positive: parent wider than the
    // sum of children+gaps; negative: children overflow it) is distributed across children by
    // flex_grow (extra space) or flex_shrink (overflow, weighted by flex_shrink * own basis, the
    // standard flex-shrink formula) — see dom_layout.hpp for the actual distribution. In a column
    // of known height (fixed, or handed down by its parent), flex_grow children share the height
    // the others leave; a row of known height stretches its auto-height children to fill it.
    float flex_grow{0.0f};
    float flex_shrink{1.0f};

    glm::vec4 background_color{0.0f, 0.0f, 0.0f, 0.0f}; // alpha 0 => no quad emitted by dom_render
    glm::vec4 highlight_color{0.0f, 0.0f, 0.0f, 0.0f};  // replaces the background while hovered or focused

    bool wz_focusable{false};                           // participates in Tab/Shift+Tab navigation (see dom_interaction.hpp)
    bool wz_clip{false};                                // Like a Unity RectMask2D: descendants draw only inside this box.
    bool wz_pointer_transparent{false};                 // Hit testing and Tab pass through the node and its descendants.

    // Fine-grained nudge on top of this node's tree-depth-derived stacking order (see
    // dom_node::computed_depth) — positive pulls a node in front of where its tree position alone
    // would place it, negative pushes it behind, without restructuring the tree. The one thing
    // this is for: a popover/dropdown (see dom_interaction.hpp's capture scope) typically sits at
    // a shallow tree depth but needs to render in front of unrelated, deeper content elsewhere in
    // the tree — an offset lets it claim that without becoming the deepest-nested node in the tree.
    float depth_offset{0.0f};
};

inline auto dom_key(std::string_view name) -> std::uint64_t {
    return std::hash<std::string_view>{}(name) | 1;
}

struct dom_text_style {
    float     glyph_height{ui_theme::k_glyph_height};
    glm::vec4 color{ui_theme::k_text};
    bool      warn_fractional_glyphs{};
};

class dom_tree;

struct dom_node {
    dom_node_kind  kind{dom_node_kind::box};
    dom_style      style;
    dom_text_style text_style; // only meaningful when kind == text
    std::u32string text;       // only meaningful when kind == text

    handle_dom_node              parent;
    std::vector<handle_dom_node> v_children;

    // Filled by dom_layout::layout_tree() every frame (layout is never incremental — see that
    // file's own comment); read by dom_render/dom_hit_test.
    glm::vec2                 computed_position{0.0f}; // top-left, in the same screen-pixel space as pipeline_simple
    glm::vec2                 computed_size{0.0f};
    // Stacking order, not a screen-space coordinate: each tree level adds 1.0 on top of its
    // parent's own computed_depth, plus this node's own style.depth_offset — read by dom_render as
    // the quad's vertex Z so overlapping nodes are resolved by the GPU depth test rather than by
    // draw order (see dom_render.hpp's push_quad). A node's own depth is always greater than its
    // parent's, so e.g. a text node automatically renders in front of the box it's nested in
    // without needing its own explicit offset.
    float                     computed_depth{0.0f};
    // Text nodes only: each wrapped line's own [begin, end) codepoint range into `text` — lets
    // dom_render re-walk glyphs per line without re-running word-wrap. Storing the full range
    // (not just each line's begin, inferring end from the next line's begin) matters specifically
    // for a line ended by an explicit '\n': wrap_text excludes that newline codepoint from the
    // line it ends, but the *next* line's begin sits one codepoint past it, so inferring this
    // line's end from the next line's begin would silently include the newline's own codepoint —
    // rendered by dom_render as a stray, visible fallback glyph.
    std::vector<wrapped_line> v_computed_lines;

    // Filled/read by dom_interaction::update() every frame; read by game/UI code.
    bool                  wz_hovered{false};
    bool                  wz_pressed{false};
    bool                  wz_focused{false};
    std::function<void()> on_click;

    // Keys reach the UI only as actions (see docs/input.md). A node may declare an input scope,
    // active while the node is hovered or holds focus, and a button may name an action: it looks
    // pressed while a binding of the action is held, and a click triggers the action.
    int           scope{-1};
    int           action{-1};
    // Requested by the focus chain only while the node holds focus, so hovering a field does not
    // take the keys of another.
    int           focus_scope{-1};
    // Names the node across rebuilds: when the focused node is destroyed, focus moves to a new node
    // with the same key. Zero is no key.
    std::uint64_t key{};

    // Hover events bubble from the current hit node up to the nearest ancestor with a handler set
    // — same bubbling on_click already gets — and are resolved as a single "effective
    // hover target" per frame (see dom_interaction.hpp's update_hover_events): moving between two
    // descendants that both bubble to the same ancestor counts as staying on that target (one
    // on_hover_move, no enter+leave pair), only a change in the *resolved* target fires
    // enter/leave. Independent of wz_hovered above, which marks the hit node and its ancestors for
    // visual feedback that doesn't need a handler at all.
    std::function<void(glm::vec2 position)> on_hover_enter;
    std::function<void(glm::vec2 position)> on_hover_move;
    std::function<void(glm::vec2 position)> on_hover_leave;

    // Drag events target whichever node bubbling resolved at confirm-press time (the same
    // press-arm idea as on_click's m_pressed), and keep going to that same node regardless of
    // where the cursor moves afterward — unlike hover, which always follows the cursor's current
    // position. This is standard drag behavior: grabbing a handle and dragging past its own edges
    // shouldn't end the drag.
    std::function<void(glm::vec2 position)>                  on_drag_start;
    std::function<void(glm::vec2 position, glm::vec2 delta)> on_drag_move;
    std::function<void(glm::vec2 position)>                  on_drag_end;

    // The wheel bubbles like a click, to the nearest ancestor of the hovered node with a handler.
    std::function<void(float notches)>                       on_wheel;
    // Runs after each layout pass, parents before children, to place what depends on final sizes.
    std::function<void()>                                    on_layout;
    // Runs on every interaction update while the node holds focus: keys and typed text.
    std::function<void(input::controls& input)>              on_focused_input;
    // Runs when a press starts on the node or any descendant, on every such ancestor, before the
    // click is resolved: a window brings itself to the front.
    std::function<void()>                                    on_press_within;
    // The inspect action over the node or a descendant opens the inspector on what it shows; the
    // nearest such ancestor of the hovered node takes it.
    std::function<void()>                                    on_inspect;
    // Builds the content of the node's tooltip inside the given box (see dom_tooltip_host.hpp).
    std::function<void(dom_tree& tree, handle_dom_node box)> tooltip;
};

// Pooled (object_pool<dom_node, handle_dom_node>) rather than owned by value in a plain tree
// structure specifically so hover/press/focus state on a node survives across frames even though
// the tree's *layout* is recomputed from scratch every frame — a handle stays valid and
// addresses the same node instance as long as the caller doesn't destroy/recreate it, so
// dom_interaction_state's remembered handles (see dom_interaction.hpp) keep meaning frame to
// frame without the UI code needing to rebuild the whole tree every time something is hovered.
class dom_tree {
public:
    auto create_box(dom_style style = {}, handle_dom_node parent = {}) -> handle_dom_node {
        return create(dom_node_kind::box, std::move(style), {}, {}, parent);
    }

    auto create_text(std::u32string text, dom_text_style text_style = {}, dom_style style = {}, handle_dom_node parent = {})
        -> handle_dom_node {
        return create(dom_node_kind::text, std::move(style), text_style, std::move(text), parent);
    }

    // No-op if either handle is dead. Re-parenting an already-parented child is not supported here
    // (this is tree *construction*, not a live re-parent operation) — build the tree top-down.
    auto add_child(handle_dom_node parent, handle_dom_node child) -> void {
        dom_node* p_parent = m_nodes.get(parent);
        dom_node* p_child  = m_nodes.get(child);
        if (!p_parent || !p_child)
            return;

        p_parent->v_children.push_back(child);
        p_child->parent = parent;
    }

    auto get(handle_dom_node handle) noexcept -> dom_node* {
        return m_nodes.get(handle);
    }

    auto get(handle_dom_node handle) const noexcept -> const dom_node* {
        return m_nodes.get(handle);
    }

    auto root() const noexcept -> handle_dom_node {
        return m_root;
    }

    auto set_root(handle_dom_node root) noexcept -> void {
        m_root = root;
    }

    // Handles from before a clear may name new nodes; the new serial tells them apart.
    auto clear() noexcept -> void {
        m_nodes.clear();
        m_root   = {};
        m_serial = next_serial();
    }

    // Tells trees, and a tree before and after a clear, apart in node instances.
    auto serial() const noexcept -> std::uint32_t { return m_serial; }

    // Removes the node and its descendants; other handles stay valid.
    auto destroy(handle_dom_node handle) -> void {
        dom_node* p_node = m_nodes.get(handle);
        if (!p_node)
            return;
        if (dom_node* p_parent = m_nodes.get(p_node->parent))
            std::erase(p_parent->v_children, handle);
        const auto children = std::move(p_node->v_children);
        for (const auto child : children) {
            if (dom_node* p_child = m_nodes.get(child))
                p_child->parent = {};
            destroy(child);
        }
        m_nodes.destroy(handle);
        if (m_root == handle)
            m_root = {};
    }

private:
    auto create(dom_node_kind kind, dom_style style, dom_text_style text_style, std::u32string text, handle_dom_node parent)
        -> handle_dom_node {
        dom_node node;
        node.kind       = kind;
        node.style      = std::move(style);
        node.text_style = text_style;
        node.text       = std::move(text);
        node.parent     = parent;

        const handle_dom_node handle = m_nodes.create(std::move(node));
        add_child(parent, handle); // no-op when parent is invalid — the root's own construction case
        return handle;
    }

    static auto next_serial() -> std::uint32_t {
        static std::atomic<std::uint32_t> counter;
        return ++counter;
    }

    object_pool<dom_node, handle_dom_node> m_nodes;
    handle_dom_node                        m_root;
    std::uint32_t                          m_serial{next_serial()};
};

// Names a node in scope requests, unique across trees.
inline auto dom_instance(const dom_tree& tree, handle_dom_node handle) -> std::uint64_t {
    return static_cast<std::uint64_t>(tree.serial()) << 56 | (static_cast<std::uint64_t>(handle.index) & 0xFFFFFFF) << 28 | (handle.generation & 0xFFFFFFF);
}
