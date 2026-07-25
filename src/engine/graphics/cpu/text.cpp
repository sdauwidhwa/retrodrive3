#include "engine/graphics/cpu/text.hpp"
#include "engine/graphics/cpu/image.hpp"

#include <cmath>

namespace {
constexpr char32_t k_replacement_character{0xFFFD};

// Fixed grid geometry of the Unifont "full Unicode BMP map" reference image — see the class
// comment in text.hpp for how these were derived from the actual asset.
constexpr std::uint32_t k_header_col_width{32};
constexpr std::uint32_t k_header_row_height{64};
} // namespace

auto unifont_atlas::load(const std::filesystem::path& path) -> unifont_atlas {
    unifont_atlas atlas;

    const cpu_image image = cpu_image::load(path, 4);
    atlas.m_width          = static_cast<std::uint32_t>(image.width());
    atlas.m_height         = static_cast<std::uint32_t>(image.height());

    const std::span<const std::uint8_t> src = image.pixels();
    atlas.m_pixels.resize(src.size());

    // Derive an ink/alpha mask from the source bitmap (dark pixel = ink = opaque, light pixel =
    // background = transparent) and force RGB to white — see the pixels() comment in text.hpp for
    // why. The source is a strict 1-bit image (no antialiasing), so there's no threshold
    // ambiguity: every pixel is either pure black or pure white.
    for (std::size_t i = 0; i + 3 < src.size(); i += 4) {
        const std::uint32_t luminance = static_cast<std::uint32_t>(src[i]) + src[i + 1] + src[i + 2];
        atlas.m_pixels[i + 0]         = 255;
        atlas.m_pixels[i + 1]         = 255;
        atlas.m_pixels[i + 2]         = 255;
        atlas.m_pixels[i + 3]         = luminance < 384 ? 255 : 0;
    }

    atlas.m_glyphs.resize(0x10000);
    for (std::uint32_t codepoint = 0; codepoint < 0x10000; ++codepoint) {
        const std::uint32_t col    = codepoint & 0xFF;
        const std::uint32_t row    = (codepoint >> 8) & 0xFF;
        const std::uint32_t cell_x = k_header_col_width + col * k_cell_size;
        const std::uint32_t cell_y = k_header_row_height + row * k_cell_size;

        // Most non-CJK glyphs only draw ink in the left half of their cell; widen to the full
        // cell only if the right half actually has ink. Defaults to half-width even for glyphs
        // with no ink at all anywhere (e.g. space), which is exactly the advance a blank glyph
        // should have.
        std::uint32_t used_width = k_cell_size / 2;
        for (std::uint32_t x = k_cell_size / 2; x < k_cell_size && used_width != k_cell_size; ++x) {
            for (std::uint32_t y = 0; y < k_cell_size; ++y) {
                const std::size_t pixel_index = (static_cast<std::size_t>(cell_y + y) * atlas.m_width + (cell_x + x)) * 4 + 3;
                if (atlas.m_pixels[pixel_index] != 0) {
                    used_width = k_cell_size;
                    break;
                }
            }
        }

        // Inset the sampled rect by half a texel on every side so the sample footprint never
        // reaches the true cell boundary — cells are packed with zero gutter (this is a reference
        // chart image, not an atlas authored with padding), so without this a texel right at the
        // edge can pull in a neighboring glyph's ink or a grid/header line. Paired with
        // VK_FILTER_NEAREST at upload time (see app.cpp): nearest sampling alone already can't
        // blend two texels together, but it can still round to the wrong one exactly at a
        // boundary, so the inset guards that edge case too. advance (the quad's own width) is
        // deliberately left alone — only the sampled UV footprint shrinks, cropping an
        // imperceptible sliver of the glyph's true edge, not the laid-out glyph box itself.
        constexpr float  k_texel_inset{0.5f};
        const glm::vec2 image_size{static_cast<float>(atlas.m_width), static_cast<float>(atlas.m_height)};
        glyph_info&      info = atlas.m_glyphs[codepoint];
        info.uv_min  = (glm::vec2{static_cast<float>(cell_x), static_cast<float>(cell_y)} + k_texel_inset) / image_size;
        info.uv_max  = (glm::vec2{static_cast<float>(cell_x + used_width), static_cast<float>(cell_y + k_cell_size)} - k_texel_inset) / image_size;
        info.advance = static_cast<float>(used_width) / static_cast<float>(k_cell_size);
    }

    return atlas;
}

auto unifont_atlas::glyph(char32_t codepoint) const noexcept -> const glyph_info& {
    if (static_cast<std::size_t>(codepoint) >= m_glyphs.size())
        return m_glyphs[k_replacement_character];
    return m_glyphs[codepoint];
}

auto ui_text_crude::load(const std::filesystem::path& atlas_path) -> ui_text_crude {
    ui_text_crude ui;
    ui.m_atlas = unifont_atlas::load(atlas_path);
    return ui;
}

auto ui_text_crude::build_mesh(std::u32string_view text, glm::vec2 origin, float glyph_height, glm::vec4 color, bool pixel_snap) const
    -> text_mesh_result {
    text_mesh_result result;
    result.vertices.reserve(text.size() * 4);
    result.indices.reserve(text.size() * 6);

    const float top    = pixel_snap ? std::round(origin.y) : origin.y;
    const float bottom = pixel_snap ? std::round(origin.y + glyph_height) : origin.y + glyph_height;

    float cursor_x = origin.x;
    for (char32_t codepoint : text) {
        const unifont_atlas::glyph_info& info        = m_atlas.glyph(codepoint);
        const float                      glyph_width = glyph_height * info.advance;

        if (glyph_width > 0.0f) {
            const auto  base_index = static_cast<std::uint32_t>(result.vertices.size());
            // Snapped independently per glyph rather than snapping the advance itself — see the
            // pixel_snap comment in text.hpp for why (avoids drift over a long line while still
            // landing every quad on the pixel grid).
            const float left  = pixel_snap ? std::round(cursor_x) : cursor_x;
            const float right = pixel_snap ? std::round(cursor_x + glyph_width) : cursor_x + glyph_width;

            result.vertices.push_back({.position = {left, top, 0.0f}, .color = color, .texcoord = {info.uv_min.x, info.uv_min.y}});
            result.vertices.push_back({.position = {right, top, 0.0f}, .color = color, .texcoord = {info.uv_max.x, info.uv_min.y}});
            result.vertices.push_back({.position = {right, bottom, 0.0f}, .color = color, .texcoord = {info.uv_max.x, info.uv_max.y}});
            result.vertices.push_back({.position = {left, bottom, 0.0f}, .color = color, .texcoord = {info.uv_min.x, info.uv_max.y}});

            result.indices.insert(
                result.indices.end(),
                {base_index + 0, base_index + 1, base_index + 2, base_index + 0, base_index + 2, base_index + 3});
        }

        cursor_x += glyph_width;
    }

    result.total_width = cursor_x - origin.x;
    return result;
}
