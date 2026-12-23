#pragma once

#include "graphics/cpu/text.hpp"
#include <glm/ext/vector_float4.hpp>
#include <string_view>

namespace ui_theme {
constexpr float k_glyph_height = static_cast<float>(graphics::unifont_atlas::k_cell_size);

constexpr float k_padding          = 12; // Inside windows and panels.
constexpr float k_gap              = 6;  // Between neighbouring items.
constexpr float k_button_padding_x = 8;
constexpr float k_button_padding_y = 4;
constexpr float k_button_height    = k_glyph_height + 2 * k_button_padding_y;
constexpr float k_scroll_width     = 10;

constexpr glm::vec4 k_background{0.035f, 0.045f, 0.065f, 1};
constexpr glm::vec4 k_inset{0.05f, 0.06f, 0.09f, 1}; // Recessed areas: scroll tracks, plot lanes.
constexpr glm::vec4 k_panel{0.08f, 0.10f, 0.14f, 1};
constexpr glm::vec4 k_overlay{0, 0, 0, 0.6f};
constexpr glm::vec4 k_title_bar{0.19f, 0.24f, 0.31f, 1};
constexpr glm::vec4 k_grip{0.39f, 0.49f, 0.59f, 1};

constexpr glm::vec4 k_button{0.13f, 0.17f, 0.23f, 1};
constexpr glm::vec4 k_hover{0.23f, 0.29f, 0.37f, 1};
constexpr glm::vec4 k_selected{0.14f, 0.38f, 0.39f, 1};
constexpr glm::vec4 k_selected_hover{0.20f, 0.50f, 0.51f, 1};
constexpr glm::vec4 k_selected_disabled{0.12f, 0.24f, 0.25f, 1};
constexpr glm::vec4 k_button_disabled{0.11f, 0.12f, 0.15f, 1};
constexpr glm::vec4 k_scroll_thumb{0.31f, 0.40f, 0.51f, 1};

constexpr glm::vec4 k_text{0.9f, 0.94f, 1, 1};
constexpr glm::vec4 k_text_muted{0.52f, 0.60f, 0.70f, 1};
constexpr glm::vec4 k_info{0.63f, 0.78f, 0.89f, 1};
constexpr glm::vec4 k_accent{1, 0.77f, 0.33f, 1}; // Warnings and markers.
constexpr glm::vec4 k_error{1, 0.49f, 0.44f, 1};

// Hover and focus lighten a control in its own hue, so whether it is on always shows.
constexpr auto highlight_of(bool wz_selected) -> glm::vec4 { return wz_selected ? k_selected_hover : k_hover; }

// Only these mark folding; + and - mean add, remove or step (docs/main.md#ui-conventions).
constexpr std::u32string_view k_fold_closed = U"\u25B8", k_fold_open = U"\u25BE";
}
