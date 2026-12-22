#pragma once

#include "ui/canvas.hpp"
#include "ui/dom_node.hpp"
#include "ui/ui_theme.hpp"

namespace input {
class controls;
}

// DOM chrome for a window whose content can be drawn by the caller. The frame declares the window
// scope, whose close action every window shares; scopes of the window's own go on content().
// Windows without a fixed layer are stacked: in a tree, the window opened or pressed last is drawn
// in front, each a k_stack_step of depth above the one behind, more than any window's content
// nests, so no window's content shows through another.
class floating_window {
public:
    static constexpr float title_height = ui_theme::k_button_height + 4;
    static constexpr float grip_size    = 16;
    static constexpr float k_stack_base = 100, k_stack_step = 64;
    static constexpr float k_above_stack = 900; // Above every stacked window, as for a dragged item.

    floating_window() = default;
    ~floating_window();
    floating_window(const floating_window&)                    = delete;
    auto operator=(const floating_window&) -> floating_window& = delete;

    ui_rect   bounds;
    glm::vec2 minimum{240, 150};

    struct handlers {
        std::function<void()>          on_close;
        std::function<void(glm::vec2)> on_drop;          // The title was dragged and released here.
        std::function<void()>          on_split;
        bool                           wz_maximizable{}; // A title button fills the game's window with it, and restores it.
    };

    auto create(dom_tree& tree, handle_dom_node parent, std::u32string title, std::optional<float> fixed_layer, handlers events) -> void;
    // In front of the other stacked windows of its tree. Opening and pressing a window raise it.
    auto raise() -> void;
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
            {frame.size.x, std::max(0.0f, frame.size.y - title_height - (m_wz_maximized ? 0 : grip_size))}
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
    auto wz_maximized() const noexcept -> bool { return m_wz_maximized; }

private:
    auto layer() const -> float;

    static inline std::vector<const floating_window*> s_v_stack; // Back to front.

    const dom_tree*      m_p_tree{};
    std::optional<float> m_fixed_layer;
    handle_dom_node      m_frame, m_content, m_grip, m_split, m_maximize, m_close;
    glm::vec2            m_drag_origin{}, m_viewport{};
    bool                 m_dragging{};
    bool                 m_moved{};
    bool                 m_wz_maximized{}; // bounds keeps the size and place to restore.
};
