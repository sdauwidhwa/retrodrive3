#pragma once

#include "engine/graphics/cpu/text.hpp"

#include <cstdint>
#include <string>
#include <vector>

struct wrapped_line {
    std::uint32_t begin{0}; // codepoint index into the source string, inclusive
    std::uint32_t end{0};   // codepoint index, exclusive
    float         width{0.0f};
};

namespace dom_text_layout_detail {

enum class token_kind : std::uint8_t { word,
                                       space,
                                       newline };

struct token {
    token_kind    kind;
    std::uint32_t begin;
    std::uint32_t end;
    float         width;
};

inline auto glyph_width(char32_t codepoint, const unifont_atlas& atlas, float glyph_height) -> float {
    return atlas.glyph(codepoint).advance * glyph_height;
}

inline auto wz_whitespace(char32_t codepoint) -> bool {
    return codepoint == U' ' || codepoint == U'\t';
}

// Splits text into maximal runs of word/space characters plus single-character newline tokens —
// the packing pass in wrap_text below only ever needs to reason about these coarse runs, not
// individual characters, which keeps it a simple greedy loop.
inline auto tokenize(std::u32string_view text, const unifont_atlas& atlas, float glyph_height) -> std::vector<token> {
    std::vector<token> tokens;
    std::uint32_t      i    = 0;
    const auto         size = static_cast<std::uint32_t>(text.size());

    while (i < size) {
        const char32_t codepoint = text[i];

        if (codepoint == U'\n') {
            tokens.push_back({.kind = token_kind::newline, .begin = i, .end = i + 1, .width = 0.0f});
            ++i;
            continue;
        }

        const bool          wz_space = wz_whitespace(codepoint);
        const std::uint32_t begin    = i;
        float               width    = 0.0f;
        while (i < size && text[i] != U'\n' && wz_whitespace(text[i]) == wz_space) {
            width += glyph_width(text[i], atlas, glyph_height);
            ++i;
        }
        tokens.push_back({.kind = wz_space ? token_kind::space : token_kind::word, .begin = begin, .end = i, .width = width});
    }

    return tokens;
}

} // namespace dom_text_layout_detail

// Greedy word-wrap against max_width. Whitespace runs and words are packed onto a line until a
// word wouldn't fit, at which point the line breaks before that word; a single word wider than
// max_width all by itself is force-broken character-by-character (its own tight loop below) so
// layout never infinite-loops or silently overflows past max_width. Trailing whitespace right
// before a wrap point stays on the earlier line rather than being trimmed — a minor cosmetic
// difference from typical browser wrapping (invisible at a line's trailing edge either way),
// acceptable for this engine's UI text.
inline auto wrap_text(std::u32string_view text, float max_width, const unifont_atlas& atlas, float glyph_height) -> std::vector<wrapped_line> {
    using namespace dom_text_layout_detail;

    std::vector<wrapped_line> lines;
    if (text.empty()) {
        lines.push_back({.begin = 0, .end = 0, .width = 0.0f});
        return lines;
    }

    const std::vector<token> tokens = tokenize(text, atlas, glyph_height);

    std::uint32_t line_start      = 0;
    float         line_width      = 0.0f;
    std::uint32_t line_end_so_far = 0; // end of the last token folded into the current line

    const auto push_line = [&](std::uint32_t end) {
        lines.push_back({.begin = line_start, .end = end, .width = line_width});
        line_start = end;
        line_width = 0.0f;
    };

    for (const token& tok : tokens) {
        if (tok.kind == token_kind::newline) {
            push_line(tok.begin);
            line_start      = tok.end;
            line_end_so_far = tok.end;
            continue;
        }

        if (tok.kind == token_kind::word && line_width > 0.0f && line_width + tok.width > max_width)
            push_line(line_end_so_far);

        if (tok.kind == token_kind::word && tok.width > max_width) {
            // The word alone is wider than max_width even on an empty line: force-break it
            // character by character rather than overflowing or looping forever.
            std::uint32_t chunk_start = tok.begin;
            float         chunk_width = 0.0f;
            for (std::uint32_t i = tok.begin; i < tok.end; ++i) {
                const float w = glyph_width(text[i], atlas, glyph_height);
                if (chunk_width > 0.0f && chunk_width + w > max_width) {
                    lines.push_back({.begin = chunk_start, .end = i, .width = chunk_width});
                    chunk_start = i;
                    chunk_width = 0.0f;
                }
                chunk_width += w;
            }
            line_start      = chunk_start;
            line_width      = chunk_width;
            line_end_so_far = tok.end;
            continue;
        }

        line_width      += tok.width;
        line_end_so_far  = tok.end;
    }

    push_line(line_end_so_far);
    return lines;
}
