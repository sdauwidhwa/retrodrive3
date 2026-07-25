#pragma once

#include "engine/graphics/pipeline_simple/pipeline_simple.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string_view>
#include <vector>

#include <glm/ext/vector_float2.hpp>
#include <glm/ext/vector_float4.hpp>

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

struct text_mesh_result {
    std::vector<rendered_object_simple_vertex> vertices;
    std::vector<std::uint32_t>                 indices;
    float                                      total_width{0.0f}; // same units as glyph_height, for the caller to center/align
};

// Crude, placeholder screen-space text rendering: owns a loaded unifont_atlas and turns a string
// into vertex data for it. Explicitly named "crude" — this exists to get real text pixels on
// screen while the DOM-styled UI rect builder is designed, not as the long-term text API; expect
// it to be replaced rather than extended much further.
class ui_text_crude {
public:
    static auto load(const std::filesystem::path& atlas_path) -> ui_text_crude;

    // Atlas texture, ready to upload via upload_simple_texture_blocking (with VK_FILTER_NEAREST —
    // see build_mesh's pixel_snap comment for why).
    auto atlas_pixels() const noexcept -> std::span<const std::byte> {
        return m_atlas.pixels();
    }

    auto atlas_width() const noexcept -> std::uint32_t {
        return m_atlas.width();
    }

    auto atlas_height() const noexcept -> std::uint32_t {
        return m_atlas.height();
    }

    // Lays out `text` as one quad per glyph (2 triangles), advancing a cursor by each glyph's
    // measured width. Coordinates are screen pixels, matching pipeline_simple's screen_to_clip:
    // origin top-left, +X right, +Y down. `origin` is the top-left corner of the first glyph —
    // glyphs hang below it (+Y), reading top-to-bottom normally when placed with an identity
    // rendered_object_simple::local_to_world. No line wrapping/multi-row layout yet — one line in,
    // one line out.
    //
    // pixel_snap (on by default) rounds each glyph's own quad corners to whole screen pixels
    // before emitting them — the other half of "pixel perfect" alongside VK_FILTER_NEAREST + the
    // UV inset in unifont_atlas::load: nearest-neighbor sampling only picks one texel per *pixel*,
    // but if the quad itself lands on a fractional pixel boundary, the rasterizer still blends
    // across that edge pixel at draw time regardless of how the texture is sampled. The cursor
    // itself accumulates in unrounded, fractional pixels between glyphs (only each glyph's own
    // emitted corners round) so a long line doesn't drift off its intended total width — the same
    // reason essentially every bitmap font renderer snaps per-glyph rather than snapping the
    // advance itself. Leave this off only if you deliberately want sub-pixel positioning (e.g.
    // smoothly animating/scrolling text).
    auto build_mesh(std::u32string_view text, glm::vec2 origin, float glyph_height, glm::vec4 color, bool pixel_snap = true) const
        -> text_mesh_result;

private:
    unifont_atlas m_atlas;
};
