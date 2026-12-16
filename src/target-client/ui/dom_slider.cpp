#include "ui/dom_slider.hpp"
#include "ui/dom_widgets.hpp"
#include "utils/utf8.hpp"
#include <charconv>
#include <cmath>
#include <fmt/format.h>

namespace {
constexpr float k_track_height{2 * ui_theme::k_glyph_height + 4}, k_field_width{72};
// The margin keeps the labels of the end values inside the track.
constexpr float k_margin{14}, k_rail_y{6}, k_rail_height{4}, k_thumb_width{8}, k_thumb_height{16};
constexpr float k_tick_y{2}, k_tick_height{12}, k_label_y{20}, k_snap_distance{6};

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
    m_v_ticks.clear();
    m_v_labels.clear();
    const auto root     = dom_row(tree, parent, style);
    m_track             = tree.create_box({.height_mode = dom_size_mode::fixed, .height = k_track_height, .flex_grow = 1}, root);
    const auto absolute = [&](glm::vec4 color) {
        return tree.create_box({.position = glm::vec2{}, .width_mode = dom_size_mode::fixed, .height_mode = dom_size_mode::fixed, .background_color = color}, m_track);
    };
    m_rail = absolute(ui_theme::k_inset);
    m_fill = absolute(ui_theme::k_selected);
    for (const float value : recommended_values) {
        m_v_ticks.push_back(absolute(ui_theme::k_text_muted));
        const auto label          = tree.create_text(text_of(value), {.color = ui_theme::k_text_muted, .warn_fractional_glyphs = true}, {.position = glm::vec2{}}, m_track);
        tree.get(label)->on_click = [this, value] { set(value); };
        m_v_labels.push_back(label);
    }
    m_thumb = absolute(ui_theme::k_text);

    auto& track         = *tree.get(m_track);
    track.on_layout     = [this] { place(); };
    track.on_drag_start = [this](glm::vec2 pointer) { drag(pointer.x); };
    track.on_drag_move  = [this](glm::vec2 pointer, glm::vec2) { drag(pointer.x); };

    m_field.max_length = 12;
    m_field.filter     = [](char32_t codepoint) -> char32_t { return (codepoint >= U'0' && codepoint <= U'9') || codepoint == U'.' || codepoint == U'-' ? codepoint : 0; };
    m_field.on_change  = [this] { typed(false); };
    m_field.on_submit  = [this] { typed(true); };
    m_field_box        = m_field.create(tree, root, atlas, {.width_mode = dom_size_mode::fixed, .width = k_field_width, .flex_shrink = 0});
    m_field.set_text(text_of(m_value));
    return root;
}

auto dom_slider::sync(float value, bool wz_dimmed) -> void {
    m_value                 = value;
    m_wz_dimmed             = wz_dimmed;
    const dom_node* p_field = m_p_tree ? m_p_tree->get(m_field_box) : nullptr;
    if (p_field && !p_field->wz_focused && m_field.text() != text_of(value))
        m_field.set_text(text_of(value));
}

auto dom_slider::text_of(float value) const -> std::u32string {
    return to_u32string(fmt::format("{:.{}f}", value, std::max(0, decimals)));
}

auto dom_slider::x_of(float value) const -> float {
    const dom_node* p_track = m_p_tree->get(m_track);
    if (!p_track)
        return 0;
    const float left     = p_track->computed_position.x + k_margin;
    const float width    = std::max(0.0f, p_track->computed_size.x - 2 * k_margin);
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
    const float     left   = origin.x + k_margin;
    const float     right  = std::max(left, origin.x + p_track->computed_size.x - k_margin);
    const float     thumb  = std::round(x_of(m_value));
    set_rect(tree, m_rail, {left, origin.y + k_rail_y}, {right - left, k_rail_height});
    set_rect(tree, m_fill, {left, origin.y + k_rail_y}, {thumb - left, k_rail_height});
    set_rect(tree, m_thumb, {thumb - k_thumb_width / 2, origin.y}, {k_thumb_width, k_thumb_height});
    set_color(tree, m_fill, m_wz_dimmed ? ui_theme::k_button_disabled : ui_theme::k_selected);
    set_color(tree, m_thumb, m_wz_dimmed ? ui_theme::k_text_muted : ui_theme::k_text);

    // A label too close to the one before it is left out; its tick stays.
    float shown_right = -std::numeric_limits<float>::infinity();
    for (size_t i = 0; i < recommended_values.size(); ++i) {
        const float value = recommended_values[i];
        const float x     = std::round(x_of(value));
        set_rect(tree, m_v_ticks[i], {x - 1, origin.y + k_tick_y}, {2, k_tick_height});
        dom_node* p_label = tree.get(m_v_labels[i]);
        if (!p_label)
            continue;
        float width{};
        for (const char32_t codepoint : p_label->text)
            width += m_p_atlas->glyph(codepoint).advance * ui_theme::k_glyph_height;
        const float label_left    = std::round(x - width / 2);
        p_label->text_style.color = value == m_value ? ui_theme::k_text : ui_theme::k_text_muted;
        if (value < range.low || value > range.high || label_left < shown_right + ui_theme::k_gap) {
            p_label->computed_size = {};
            p_label->v_computed_lines.clear();
            continue;
        }
        p_label->computed_position = {label_left, origin.y + k_label_y};
        p_label->computed_size     = {width, ui_theme::k_glyph_height};
        p_label->v_computed_lines  = {
            {.begin = 0, .end = static_cast<std::uint32_t>(p_label->text.size()), .width = width}
        };
        shown_right = label_left + width;
    }
}

auto dom_slider::drag(float pointer_x) -> void {
    const dom_node* p_track = m_p_tree->get(m_track);
    if (!p_track)
        return;
    const float width    = p_track->computed_size.x - 2 * k_margin;
    const float fraction = width > 0 ? std::clamp((pointer_x - p_track->computed_position.x - k_margin) / width, 0.0f, 1.0f) : 0.0f;
    float       value    = range.low + fraction * (range.high - range.low);
    if (increment > 0)
        value = range.low + std::round((value - range.low) / increment) * increment;
    value         = std::clamp(value, range.low, range.high);
    float nearest = k_snap_distance;
    for (const float recommended : recommended_values)
        if (recommended >= range.low && recommended <= range.high && std::abs(x_of(recommended) - pointer_x) <= nearest) {
            nearest = std::abs(x_of(recommended) - pointer_x);
            value   = recommended;
        }
    set(value);
}

auto dom_slider::typed(bool wz_submit) -> void {
    std::string text;
    for (const char32_t codepoint : m_field.text())
        text.push_back(static_cast<char>(codepoint));
    float value{};
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    const auto allowed      = override_range.value_or(range);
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
