#pragma once

#include "ui/canvas.hpp"
#include "ui/ui_theme.hpp"
#include <algorithm>

// Vertical scroll position over content longer than its view, in the caller's units (pixels or
// rows). The track is where the thumb is drawn; pressing it jumps there and dragging follows.
struct scroll_bar {
    float offset{};
    bool  wz_dragging{};

    static auto range(float content, float view) -> float { return std::max(0.0f, content - view); }
    auto        clamp(float content, float view) -> void { offset = std::clamp(offset, 0.0f, range(content, view)); }
    auto        wheel(float notches, float step, float content, float view) -> void {
        offset -= notches * step;
        clamp(content, view);
    }
    auto drag(float pointer_y, ui_rect track, float content, float view) -> void {
        const float fraction = track.size.y > 0 ? std::clamp((pointer_y - track.position.y) / track.size.y, 0.0f, 1.0f) : 0.0f;
        offset               = fraction * range(content, view);
    }
    // Starts on a press inside the track and follows the pointer until release.
    auto update(glm::vec2 pointer, bool wz_press, bool wz_down, ui_rect track, float content, float view) -> void {
        wz_dragging = wz_down && (wz_dragging || (wz_press && track.wz_contains(pointer)));
        if (wz_dragging)
            drag(pointer.y, track, content, view);
    }
    auto thumb(ui_rect track, float content, float view) const -> ui_rect {
        const float ratio  = content > 0 ? std::min(1.0f, view / content) : 1.0f;
        const float height = std::min(track.size.y, std::max(18.0f, ratio * track.size.y));
        const float scroll = range(content, view);
        return {
            {track.position.x, track.position.y + (scroll > 0 ? offset / scroll : 0) * (track.size.y - height)},
            {track.size.x,     height                                                                         }
        };
    }
    auto draw(ui_canvas& canvas, ui_rect track, float content, float view, float depth) const -> void {
        canvas.fill(track, ui_theme::k_inset, depth);
        if (range(content, view) > 0)
            canvas.fill(thumb(track, content, view), ui_theme::k_scroll_thumb, depth + 1);
    }
};
