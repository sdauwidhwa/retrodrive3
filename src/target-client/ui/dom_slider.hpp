#pragma once

#include "ui/dom_text_field.hpp"

struct dom_slider_range {
    float low{}, high{1};
};

// A number dragged along a track or typed into the box beside it, with a button for each
// recommended value below. Dragging moves by increment within range. Typed values are clamped to range unless wz_allow_override_range, as for gameplay
// options a player may push past the recommended range. The caller keeps the value: sync shows it
// every frame, and on_change reports each change made here.
class dom_slider {
public:
    dom_slider_range           range;
    bool                       wz_allow_override_range{};
    float                      increment{1};
    int                        decimals{};
    std::vector<float>         recommended_values;
    std::function<void(float)> on_change;

    auto create(dom_tree& tree, handle_dom_node parent, const graphics::unifont_atlas& atlas, dom_style style = {}) -> handle_dom_node;
    // Text being typed is left alone until the box loses focus.
    auto sync(float value, bool wz_dimmed) -> void;

private:
    auto place() -> void;
    auto drag(float pointer_x) -> void;
    auto typed(bool wz_submit) -> void;
    auto set(float value) -> void;
    auto text_of(float value) const -> std::u32string;
    auto x_of(float value) const -> float;

    dom_tree*                      m_p_tree{};
    const graphics::unifont_atlas* m_p_atlas{};
    dom_text_field                 m_field;
    handle_dom_node                m_track, m_rail, m_fill, m_thumb, m_field_box;
    std::vector<handle_dom_node>   m_v_recommended_buttons;
    float                          m_value{};
    bool                           m_wz_dimmed{};
};
