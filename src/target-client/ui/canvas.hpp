#pragma once

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ui/ui_theme.hpp"
#include <glm/ext/vector_float2.hpp>
#include <glm/ext/vector_float4.hpp>

// Immediate screen-space commands for diagnostic plots. The existing DOM renderer batches them
// with its white texture and font atlas; no extra Vulkan resources or per-event DOM nodes.
struct ui_rect {
    glm::vec2 position{};
    glm::vec2 size{};

    auto wz_contains(glm::vec2 point) const noexcept -> bool {
        return size.x > 0 && size.y > 0 && point.x >= position.x && point.y >= position.y &&
               point.x < position.x + size.x && point.y < position.y + size.y;
    }

    auto intersect(ui_rect other) const noexcept -> ui_rect {
        const glm::vec2 first{std::max(position.x, other.position.x), std::max(position.y, other.position.y)};
        const glm::vec2 last{std::min(position.x + size.x, other.position.x + other.size.x),
                             std::min(position.y + size.y, other.position.y + other.size.y)};
        return {
            first,
            {std::max(0.0f, last.x - first.x), std::max(0.0f, last.y - first.y)}
        };
    }
};

// UTF-8 to code points; malformed sequences become U+FFFD.
inline auto to_u32string(std::string_view utf8) -> std::u32string {
    std::u32string decoded;
    decoded.reserve(utf8.size());
    for (std::size_t i = 0; i < utf8.size();) {
        const auto lead      = static_cast<unsigned char>(utf8[i++]);
        char32_t   codepoint = lead;
        int        remaining = 0;
        char32_t   minimum   = 0;
        if (lead >= 0xc2 && lead <= 0xdf) {
            codepoint = lead & 0x1f;
            remaining = 1;
            minimum   = 0x80;
        } else if (lead >= 0xe0 && lead <= 0xef) {
            codepoint = lead & 0x0f;
            remaining = 2;
            minimum   = 0x800;
        } else if (lead >= 0xf0 && lead <= 0xf4) {
            codepoint = lead & 7;
            remaining = 3;
            minimum   = 0x10000;
        } else if (lead >= 0x80)
            codepoint = char32_t{0xfffd};
        bool valid = true;
        for (int continuation = 0; continuation < remaining; ++continuation) {
            if (i >= utf8.size() || (static_cast<unsigned char>(utf8[i]) & 0xc0) != 0x80) {
                valid = false;
                break;
            }
            codepoint = (codepoint << 6) | (static_cast<unsigned char>(utf8[i++]) & 0x3f);
        }
        if (!valid || codepoint < minimum || codepoint > 0x10ffff || (codepoint >= 0xd800 && codepoint <= 0xdfff))
            codepoint = char32_t{0xfffd};
        decoded.push_back(codepoint);
    }
    return decoded;
}

class ui_canvas {
public:
    struct rectangle {
        ui_rect   bounds;
        glm::vec4 color;
        float     depth;
    };
    struct label {
        ui_rect        bounds;
        std::u32string text;
        glm::vec4      color;
        float          height;
        float          depth;
        bool           warn_fractional_glyphs{};
    };

    bool                   wz_replace_dom{true};
    std::vector<rectangle> rectangles;
    std::vector<label>     labels;

    auto clear() -> void {
        rectangles.clear();
        labels.clear();
    }

    auto fill(ui_rect bounds, glm::vec4 color, float depth = 400.0f) -> void {
        if (bounds.size.x > 0 && bounds.size.y > 0 && color.w > 0)
            rectangles.push_back({bounds, color, depth});
    }

    auto text(ui_rect bounds, std::string_view utf8, float height = ui_theme::k_glyph_height, glm::vec4 color = ui_theme::k_text, float depth = 410.0f, bool warn_fractional_glyphs = false) -> void {
        if (bounds.size.x <= 0 || bounds.size.y <= 0 || utf8.empty())
            return;
        auto decoded = to_u32string(utf8);
        std::ranges::replace_if(decoded, [](char32_t codepoint) { return codepoint < U' '; }, U' ');
        labels.push_back({bounds, std::move(decoded), color, height, depth, warn_fractional_glyphs});
    }
};
