#pragma once

#include "ui/canvas.hpp"
#include "ui/dom_node.hpp"

// DOM chrome for a window whose content can be drawn by the caller.
class floating_window {
public:
    static constexpr float title_height = 28;
    static constexpr float grip_size = 16;

    ui_rect bounds;
    glm::vec2 minimum{240, 150};

    auto create(dom_tree& tree, handle_dom_node parent, std::u32string title, float layer,
                std::function<void(glm::vec2)> on_drop = {}, std::function<void()> on_split = {}) -> void;
    auto layout(dom_tree& tree, glm::vec2 viewport) -> void;
    auto title_bounds() const noexcept -> ui_rect { return {bounds.position, {bounds.size.x, title_height}}; }
    auto content_bounds() const noexcept -> ui_rect {
        return {bounds.position + glm::vec2{0, title_height}, {bounds.size.x, std::max(0.0f, bounds.size.y - title_height - grip_size)}};
    }
    auto wz_dragging() const noexcept -> bool { return m_dragging; }
    auto cancel_drag() noexcept -> void { m_dragging = false; }
    auto position_before_drag() const noexcept -> glm::vec2 { return m_drag_origin; }

private:
    handle_dom_node m_frame, m_grip, m_split;
    glm::vec2 m_drag_origin{};
    bool m_dragging{};
    bool m_moved{};
};
