#pragma once

#include "ui/canvas.hpp"
#include "ui/dom_node.hpp"
#include "ui/ui_theme.hpp"

namespace input {
class controls;
}

// DOM chrome for a window whose content can be drawn by the caller. The frame declares the window
// scope, whose close action every window shares; scopes of the window's own go on content().
class floating_window {
public:
    static constexpr float title_height = ui_theme::k_button_height + 4;
    static constexpr float grip_size    = 16;

    ui_rect   bounds;
    glm::vec2 minimum{240, 150};

    struct handlers {
        std::function<void()>          on_close;
        std::function<void(glm::vec2)> on_drop; // The title was dragged and released here.
        std::function<void()>          on_split;
    };

    auto create(dom_tree& tree, handle_dom_node parent, std::u32string title, float layer, handlers events) -> void;
    auto layout(dom_tree& tree, glm::vec2 viewport) -> void;
    auto pixel_bounds() const noexcept -> ui_rect;
    auto title_bounds() const noexcept -> ui_rect {
        const auto frame = pixel_bounds();
        return {
            frame.position,
            {frame.size.x, title_height}
        };
    }
    auto content_bounds() const noexcept -> ui_rect {
        const auto frame = pixel_bounds();
        return {
            frame.position + glm::vec2{0, title_height},
            {frame.size.x, std::max(0.0f, frame.size.y - title_height - grip_size)}
        };
    }
    auto frame() const noexcept -> handle_dom_node { return m_frame; }
    auto instance() const -> std::uint64_t;
    // The close action fired in this window: it is hovered, focused or the host's current window.
    auto wz_close_fired(const input::controls& input) const -> bool;
    auto content() const noexcept -> handle_dom_node { return m_content; } // Fills content_bounds(); the grip stays on top.
    auto wz_dragging() const noexcept -> bool { return m_dragging; }
    auto cancel_drag() noexcept -> void { m_dragging = false; }
    auto position_before_drag() const noexcept -> glm::vec2 { return m_drag_origin; }

private:
    const dom_tree* m_p_tree{};
    handle_dom_node m_frame, m_content, m_grip, m_split, m_close;
    glm::vec2       m_drag_origin{};
    bool            m_dragging{};
    bool            m_moved{};
};
