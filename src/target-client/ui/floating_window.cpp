#include "ui/floating_window.hpp"
#include <glm/common.hpp>

auto floating_window::create(dom_tree& tree, handle_dom_node parent, std::u32string title, float layer,
                             std::function<void(glm::vec2)> on_drop, std::function<void()> on_split) -> void {
    m_frame = tree.create_box({.position = bounds.position,
                               .width_mode = dom_size_mode::fixed, .width = bounds.size.x,
                               .height_mode = dom_size_mode::fixed, .height = bounds.size.y,
                               .background_color = {0.08f, 0.10f, 0.14f, 1}, .depth_offset = layer}, parent);
    const auto header = tree.create_box({.height_mode = dom_size_mode::fixed, .height = title_height,
                                         .padding_left = 9, .padding_top = 5,
                                         .background_color = {0.19f, 0.24f, 0.31f, 1}}, m_frame);
    tree.create_text(std::move(title), {.glyph_height = 16}, {}, header);
    auto& title_node = *tree.get(header);
    title_node.on_drag_start = [this](glm::vec2) {
        m_drag_origin = bounds.position;
        m_dragging = true;
        m_moved = false;
    };
    title_node.on_drag_move = [this](glm::vec2, glm::vec2 delta) {
        m_moved |= delta != glm::vec2{};
        bounds.position += delta;
    };
    title_node.on_drag_end = [this, drop = std::move(on_drop)](glm::vec2 point) {
        m_dragging = false;
        if (drop && m_moved)
            drop(point);
    };

    m_grip = tree.create_box({.position = glm::vec2{}, .width_mode = dom_size_mode::fixed, .width = grip_size,
                             .height_mode = dom_size_mode::fixed, .height = grip_size,
                             .background_color = {0.39f, 0.49f, 0.59f, 1}}, m_frame);
    auto& grip = *tree.get(m_grip);
    grip.on_drag_start = [this](glm::vec2) { m_dragging = true; };
    grip.on_drag_move = [this](glm::vec2, glm::vec2 delta) { bounds.size += delta; };
    grip.on_drag_end = [this](glm::vec2) { m_dragging = false; };

    m_split = {};
    if (on_split) {
        m_split = tree.create_box({.position = glm::vec2{}, .width_mode = dom_size_mode::fixed, .width = 66,
                                  .height_mode = dom_size_mode::fixed, .height = 22, .padding_left = 7,
                                  .background_color = {0.27f, 0.34f, 0.43f, 1}, .wz_focusable = true, .depth_offset = 4}, m_frame);
        tree.create_text(U"Split", {.glyph_height = 16}, {}, m_split);
        tree.get(m_split)->on_click = std::move(on_split);
    }
}

auto floating_window::layout(dom_tree& tree, glm::vec2 viewport) -> void {
    viewport = glm::max(viewport, glm::vec2{0});
    bounds.size = glm::clamp(bounds.size, glm::min(minimum, viewport), viewport);
    bounds.position = glm::clamp(bounds.position, glm::vec2{0}, viewport - bounds.size);
    const auto pixels = pixel_bounds();
    auto& frame = tree.get(m_frame)->style;
    frame.position = pixels.position;
    frame.width = pixels.size.x;
    frame.height = pixels.size.y;
    tree.get(m_grip)->style.position = glm::max(glm::vec2{0}, pixels.size - glm::vec2{grip_size});
    if (auto* split = tree.get(m_split))
        split->style.position = {std::max(0.0f, pixels.size.x - 70), 3};
}

auto floating_window::pixel_bounds() const noexcept -> ui_rect {
    // Keep subpixel drag deltas in bounds, and snap only the visible and hit-tested edges.
    const auto start = glm::round(bounds.position);
    return {start, glm::round(bounds.position + bounds.size) - start};
}
