#include "ui/dom_slider.hpp"
#include "ui/dom_widgets.hpp"
#include "utils/utf8.hpp"
#include <charconv>
#include <cmath>
#include <fmt/format.h>
#include <limits>

namespace {
constexpr float k_field_width{72}, k_rail_height{4}, k_thumb_width{8}, k_thumb_height{16};

auto set_rect(dom_tree& tree, handle_dom_node handle, glm::vec2 position, glm::vec2 size) -> void {
    if (dom_node* p_node = tree.get(handle)) {
        p_node->computed_position = position;
        p_node->computed_size     = size;
    }
}

auto set_color(dom_tree& tree, handle_dom_node handle, glm::vec4 color) -> void {
    if (dom_node* p_node = tree.get(handle))
        p_node->style.background_color = color;
}
}

auto dom_slider::create(dom_tree& tree, handle_dom_node parent, const graphics::unifont_atlas& atlas, dom_style style) -> handle_dom_node {
    m_p_tree  = &tree;
    m_p_atlas = &atlas;
    m_v_recommended_buttons.clear();
    style.gap           = ui_theme::k_gap;
    const auto root     = tree.create_box(style, parent);
    const auto top      = dom_row(tree, root);
    m_track             = tree.create_box({.height_mode = dom_size_mode::fixed, .height = ui_theme::k_button_height, .flex_grow = 1}, top);
    const auto absolute = [&](glm::vec4 color) {
        return tree.create_box({.position = glm::vec2{}, .width_mode = dom_size_mode::fixed, .height_mode = dom_size_mode::fixed, .background_color = color}, m_track);
    };
    m_rail  = absolute(ui_theme::k_inset);
    m_fill  = absolute(ui_theme::k_selected);
    m_thumb = absolute(ui_theme::k_text);

    auto& track         = *tree.get(m_track);
    track.on_layout     = [this] { place(); };
    track.on_drag_start = [this](glm::vec2 pointer) { drag(pointer.x); };
    track.on_drag_move  = [this](glm::vec2 pointer, glm::vec2) { drag(pointer.x); };

    m_field.max_length = 12;
    m_field.filter     = [](char32_t codepoint) -> char32_t { return (codepoint >= U'0' && codepoint <= U'9') || codepoint == U'.' || codepoint == U'-' ? codepoint : 0; };
    m_field.on_change  = [this] { typed(false); };
    m_field.on_submit  = [this] { typed(true); };
    m_field_box        = m_field.create(tree, top, atlas, {.width_mode = dom_size_mode::fixed, .width = k_field_width, .flex_shrink = 0});
    m_field.set_text(text_of(m_value));

    if (!recommended_values.empty()) {
        const auto buttons = dom_row(tree, root);
        for (size_t i = 0; i < recommended_values.size(); ++i)
            m_v_recommended_buttons.push_back(dom_button(tree, buttons, {}, {.width_mode = dom_size_mode::fit, .flex_shrink = 0}));
    }
    sync(m_value, m_wz_dimmed);
    return root;
}

auto dom_slider::sync(float value, bool wz_dimmed) -> void {
    m_value     = value;
    m_wz_dimmed = wz_dimmed;
    if (!m_p_tree)
        return;
    const dom_node* p_field = m_p_tree->get(m_field_box);
    if (p_field && !p_field->wz_focused && m_field.text() != text_of(value))
        m_field.set_text(text_of(value));
    for (size_t i = 0; i < m_v_recommended_buttons.size(); ++i) {
        const float recommended = recommended_values[i];
        dom_button_set(*m_p_tree, m_v_recommended_buttons[i], {.label = text_of(recommended), .on_click = [this, recommended] { set(recommended); }, .wz_selected = recommended == value});
    }
}

auto dom_slider::text_of(float value) const -> std::u32string {
    return to_u32string(fmt::format("{:.{}f}", value, std::max(0, decimals)));
}

auto dom_slider::x_of(float value) const -> float {
    const dom_node* p_track = m_p_tree->get(m_track);
    if (!p_track)
        return 0;
    const float left     = p_track->computed_position.x + k_thumb_width / 2;
    const float width    = std::max(0.0f, p_track->computed_size.x - k_thumb_width);
    const float span     = range.high - range.low;
    const float fraction = span > 0 ? std::clamp((value - range.low) / span, 0.0f, 1.0f) : 0.0f;
    return left + fraction * width;
}

auto dom_slider::place() -> void {
    auto&           tree    = *m_p_tree;
    const dom_node* p_track = tree.get(m_track);
    if (!p_track)
        return;
    const glm::vec2 origin = p_track->computed_position;
    const float     left   = x_of(range.low);
    const float     right  = x_of(range.high);
    const float     thumb  = std::round(x_of(m_value));
    const float     rail_y = origin.y + std::round((p_track->computed_size.y - k_rail_height) / 2);
    set_rect(tree, m_rail, {left, rail_y}, {right - left, k_rail_height});
    set_rect(tree, m_fill, {left, rail_y}, {thumb - left, k_rail_height});
    set_rect(tree, m_thumb, {thumb - k_thumb_width / 2, origin.y + std::round((p_track->computed_size.y - k_thumb_height) / 2)}, {k_thumb_width, k_thumb_height});
    set_color(tree, m_fill, m_wz_dimmed ? ui_theme::k_button_disabled : ui_theme::k_selected);
    set_color(tree, m_thumb, m_wz_dimmed ? ui_theme::k_text_muted : ui_theme::k_text);
}

auto dom_slider::drag(float pointer_x) -> void {
    const dom_node* p_track = m_p_tree->get(m_track);
    if (!p_track)
        return;
    const float width    = p_track->computed_size.x - k_thumb_width;
    const float fraction = width > 0 ? std::clamp((pointer_x - p_track->computed_position.x - k_thumb_width / 2) / width, 0.0f, 1.0f) : 0.0f;
    float       value    = range.low + fraction * (range.high - range.low);
    if (increment > 0)
        value = range.low + std::round((value - range.low) / increment) * increment;
    set(std::clamp(value, range.low, range.high));
}

auto dom_slider::typed(bool wz_submit) -> void {
    std::string text;
    for (const char32_t codepoint : m_field.text())
        text.push_back(static_cast<char>(codepoint));
    float value{};
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    const auto allowed      = wz_allow_override_range ? dom_slider_range{-std::numeric_limits<float>::max(), std::numeric_limits<float>::max()} : range;
    const bool wz_parsed    = error == std::errc{} && end == text.data() + text.size() && std::isfinite(value);
    const auto scale        = std::pow(10.0f, static_cast<float>(std::max(0, decimals)));
    if (wz_parsed)
        value = std::round(value * scale) / scale;
    if (!wz_submit) {
        // While typing, only a usable value is taken, and the text stays as typed.
        if (!wz_parsed || value < allowed.low || value > allowed.high)
            return;
        m_value = value;
        if (on_change)
            on_change(value);
        return;
    }
    set(wz_parsed ? std::clamp(value, allowed.low, allowed.high) : m_value);
    m_field.set_text(text_of(m_value));
}

auto dom_slider::set(float value) -> void {
    m_value                 = value;
    const dom_node* p_field = m_p_tree->get(m_field_box);
    if (p_field && !p_field->wz_focused)
        m_field.set_text(text_of(value));
    place();
    if (on_change)
        on_change(value);
}
