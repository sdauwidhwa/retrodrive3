#include "ui/floating_window.hpp"
#include "input/controls.hpp"
#include "ui/dom_widgets.hpp"
#include <glm/common.hpp>

namespace {
constexpr float k_close_width = ui_theme::k_button_height;
constexpr float k_split_width = 56;
constexpr float k_title_inset = (floating_window::title_height - ui_theme::k_button_height) / 2;
}

floating_window::~floating_window() {
    if (!m_fixed_layer)
        std::erase(s_v_stack, this);
}

auto floating_window::raise() -> void {
    if (m_fixed_layer)
        return;
    std::erase(s_v_stack, this);
    s_v_stack.push_back(this);
}

auto floating_window::layer() const -> float {
    if (m_fixed_layer)
        return *m_fixed_layer;
    float rank{};
    for (const auto* p_window : s_v_stack) {
        if (p_window == this)
            break;
        rank += p_window->m_p_tree == m_p_tree ? 1.0f : 0.0f;
    }
    return k_stack_base + rank * k_stack_step;
}

auto floating_window::create(dom_tree& tree, handle_dom_node parent, std::u32string title, std::optional<float> fixed_layer, handlers events) -> void {
    m_p_tree      = &tree;
    m_fixed_layer = fixed_layer;
    if (!m_fixed_layer && !std::ranges::contains(s_v_stack, this))
        s_v_stack.push_back(this);
    m_frame                  = tree.create_box({.position         = bounds.position,
                                                .width_mode       = dom_size_mode::fixed,
                                                .width            = bounds.size.x,
                                                .height_mode      = dom_size_mode::fixed,
                                                .height           = bounds.size.y,
                                                .background_color = ui_theme::k_panel,
                                                .depth_offset     = layer()},
                                               parent);
    tree.get(m_frame)->scope = static_cast<int>(input::scope_id::window);
    if (!m_fixed_layer)
        tree.get(m_frame)->on_press_within = [this] { raise(); };
    const auto header = tree.create_box({.height_mode = dom_size_mode::fixed, .height = title_height, .padding_left = ui_theme::k_padding, .padding_top = (title_height - ui_theme::k_glyph_height) / 2, .background_color = ui_theme::k_title_bar}, m_frame);
    tree.create_text(std::move(title), {}, {}, header);
    auto& title_node         = *tree.get(header);
    title_node.on_drag_start = [this](glm::vec2) {
        if (m_wz_maximized)
            return;
        m_drag_origin = bounds.position;
        m_dragging    = true;
        m_moved       = false;
    };
    title_node.on_drag_move = [this](glm::vec2, glm::vec2 delta) {
        if (!m_dragging)
            return;
        m_moved         |= delta != glm::vec2{};
        bounds.position += delta;
    };
    title_node.on_drag_end = [this, drop = std::move(events.on_drop)](glm::vec2 point) {
        if (std::exchange(m_dragging, false) && drop && m_moved)
            drop(point);
    };

    m_content          = tree.create_box({.padding_bottom = grip_size, .flex_grow = 1}, m_frame);
    m_grip             = tree.create_box({.position = glm::vec2{}, .width_mode = dom_size_mode::fixed, .width = grip_size, .height_mode = dom_size_mode::fixed, .height = grip_size, .background_color = ui_theme::k_grip, .depth_offset = 8}, m_frame);
    auto& grip         = *tree.get(m_grip);
    grip.on_drag_start = [this](glm::vec2) { m_dragging = true; };
    grip.on_drag_move  = [this](glm::vec2, glm::vec2 delta) { bounds.size += delta; };
    grip.on_drag_end   = [this](glm::vec2) { m_dragging = false; };

    const auto title_button = [&](std::u32string label, std::function<void()> action, float width) {
        if (!action)
            return handle_dom_node{};
        return dom_button(tree, m_frame, {.label = std::move(label), .on_click = std::move(action)}, {.position = glm::vec2{}, .width_mode = dom_size_mode::fixed, .width = width, .height_mode = dom_size_mode::fixed, .height = ui_theme::k_button_height, .depth_offset = 4});
    };
    m_split = title_button(U"Split", std::move(events.on_split), k_split_width);
    if (!events.wz_maximizable)
        m_wz_maximized = false;
    m_maximize = title_button(U"", events.wz_maximizable ? std::function<void()>{[this] { m_wz_maximized = !m_wz_maximized; }} : std::function<void()>{}, k_close_width);
    m_close    = title_button(U"×", std::move(events.on_close), k_close_width);
}

auto floating_window::layout(dom_tree& tree, glm::vec2 viewport) -> void {
    viewport           = glm::max(viewport, glm::vec2{0});
    bounds.size        = glm::clamp(bounds.size, glm::min(minimum, viewport), viewport);
    bounds.position    = glm::clamp(bounds.position, glm::vec2{0}, viewport - bounds.size);
    m_viewport         = viewport;
    const auto pixels  = pixel_bounds();
    auto&      frame   = tree.get(m_frame)->style;
    frame.depth_offset = layer();
    frame.position     = pixels.position;
    frame.width        = pixels.size.x;
    frame.height       = pixels.size.y;
    auto& grip         = tree.get(m_grip)->style;
    grip.position      = glm::max(glm::vec2{0}, pixels.size - glm::vec2{grip_size});
    grip.width = grip.height                  = m_wz_maximized ? 0 : grip_size;
    tree.get(m_content)->style.padding_bottom = m_wz_maximized ? 0 : grip_size;
    if (const auto* p_maximize = tree.get(m_maximize))
        if (auto* p_label = tree.get(p_maximize->v_children.front()))
            p_label->text = m_wz_maximized ? U"\u25A3" : U"\u25A1";
    float right = pixels.size.x - k_title_inset;
    for (const auto button : {m_close, m_maximize, m_split})
        if (auto* p_button = tree.get(button)) {
            right                    -= p_button->style.width;
            p_button->style.position  = glm::vec2{std::max(0.0f, right), k_title_inset};
            right                    -= ui_theme::k_gap;
        }
}

auto floating_window::instance() const -> std::uint64_t {
    return m_p_tree && m_p_tree->get(m_frame) ? dom_instance(*m_p_tree, m_frame) : 0;
}

auto floating_window::wz_close_fired(const input::controls& input) const -> bool {
    const auto id = instance();
    return id && input.fired_in(input::act::window_close, id);
}

auto floating_window::pixel_bounds() const noexcept -> ui_rect {
    if (m_wz_maximized)
        return {glm::vec2{0}, glm::round(m_viewport)};
    // Keep subpixel drag deltas in bounds, and snap only the visible and hit-tested edges.
    const auto start = glm::round(bounds.position);
    return {start, glm::round(bounds.position + bounds.size) - start};
}
