#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <vector>

#include <glm/ext/vector_float2.hpp>

namespace graphics {

// Loads GNU Unifont's "full Unicode BMP map" reference image (assets/Unifont_Full_Map.png) as a
// bindless-texture-ready RGBA8 ink/alpha mask, and answers the per-codepoint questions needed to
// lay out text: each glyph's UV rect, and how many pixels of its cell it actually uses.
//
// The image's layout (verified against the actual asset, not assumed): a 32px header column and
// 64px header row of hex labels, then a flat 256x256 grid of 16x16 glyph cells covering the whole
// Basic Multilingual Plane — column = codepoint & 0xFF, row = codepoint >> 8. Every glyph is
// stored in a uniform 16px-wide cell but most non-CJK glyphs only draw ink in the left half;
// there's no separate metrics file shipped with the image, so the actual advance width is
// measured by scanning each cell for ink rather than assumed.
class unifont_atlas {
public:
    static constexpr std::uint32_t k_cell_size{16};

    struct glyph_info {
        glm::vec2 uv_min{0.0f};
        glm::vec2 uv_max{0.0f};
        float     advance{1.0f}; // fraction of k_cell_size this glyph actually uses (0..1]
    };

    static auto load(const std::filesystem::path& path) -> unifont_atlas;

    // RGB is always white; alpha is the ink mask (opaque where the source bitmap was dark,
    // transparent where it was light) — ready to upload via upload_simple_texture_blocking and
    // let the caller's vertex/push-constant color decide the rendered text color via the
    // standard texture*color modulate simple_object.frag.hlsl already does.
    auto pixels() const noexcept -> std::span<const std::byte> {
        return std::as_bytes(std::span{m_pixels});
    }

    auto width() const noexcept -> std::uint32_t {
        return m_width;
    }

    auto height() const noexcept -> std::uint32_t {
        return m_height;
    }

    // Falls back to U+FFFD (replacement character) for anything outside the Basic Multilingual
    // Plane this atlas covers.
    auto glyph(char32_t codepoint) const noexcept -> const glyph_info&;

private:
    std::uint32_t             m_width{0};
    std::uint32_t             m_height{0};
    std::vector<std::uint8_t> m_pixels;
    std::vector<glyph_info>   m_glyphs; // one entry per codepoint 0..0xFFFF, precomputed at load()
};
} // namespace graphics
