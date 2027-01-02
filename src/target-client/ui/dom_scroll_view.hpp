#pragma once

#include "ui/dom_node.hpp"
#include "ui/scroll_bar.hpp"

// Like a Unity ScrollRect: a viewport that clips a content box taller than itself, with a vertical
// scroll bar beside it. Children go under content(). After each layout the view clamps the offset
// and places the content and the thumb, so a resize never shows a stale frame. It needs a known
// height: a fixed height, or flex_grow in a column of known height.
// The offset lives here rather than in the nodes, so creating the nodes again keeps it. Call
// scroll_to_top when the content becomes that of something else.
class dom_scroll_view {
public:
    float step{3 * ui_theme::k_glyph_height}; // Pixels per wheel notch.

    auto create(dom_tree& tree, handle_dom_node parent, dom_style style = {}) -> handle_dom_node;
    auto content() const noexcept -> handle_dom_node { return m_content; }
    auto scroll_to_top() noexcept -> void { m_bar.offset = 0; }
    auto scroll_to_bottom() noexcept -> void { m_bar.offset = std::numeric_limits<float>::max(); } // Clamped after layout.

private:
    auto place() -> void;
    auto drag(glm::vec2 pointer) -> void;
    struct heights {
        float content, view;
    };
    auto extent() const -> heights;

    dom_tree*       m_p_tree{};
    scroll_bar      m_bar;
    handle_dom_node m_viewport, m_content, m_track, m_thumb;
};
