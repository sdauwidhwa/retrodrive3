#pragma once

#include "ui/dom_scroll_view.hpp"

// A spreadsheet of fixed-width columns. The header row stays at the top while the rows scroll, and
// the leading frozen columns stay at the left while the others scroll sideways. The cells of a row
// share its height, and lines separate them. Like dom_scroll_view, it needs a known height and
// keeps its scroll position when created again.
class dom_table {
public:
    float step{8 * ui_theme::k_glyph_height}; // Pixels per wheel notch over the header or the horizontal bar.

    auto create(dom_tree& tree, handle_dom_node parent, dom_style style = {}) -> handle_dom_node;
    // Removes every row and sets the columns. The scroll position stays, clamped at the next layout.
    auto reset(std::vector<float> v_column_widths, size_t frozen_columns) -> void;
    // One box per column, laying its content out in a row.
    auto add_header_row() -> std::vector<handle_dom_node>;
    auto add_row() -> std::vector<handle_dom_node>;
    // A row of two boxes: one across the frozen columns, and one across the others or as wide as
    // scrolling_width.
    auto add_free_row(float scrolling_width = 0) -> std::pair<handle_dom_node, handle_dom_node>;
    // From the left of the first scrolling column.
    auto column_offset(size_t column) const -> float;
    auto scroll_to_start() noexcept -> void;

private:
    struct row_parts {
        handle_dom_node row, frozen, strip;
        bool            wz_cells{};
    };
    auto add_parts(handle_dom_node parent, bool wz_header, bool wz_cells, float scrolling_width) -> row_parts;
    auto span(size_t begin, size_t end) const -> float;
    auto place() -> void;
    auto drag(glm::vec2 pointer) -> void;

    dom_tree*              m_p_tree{};
    dom_scroll_view        m_body;
    scroll_bar             m_bar; // Sideways, in pixels.
    std::vector<float>     m_v_widths;
    size_t                 m_frozen{};
    handle_dom_node        m_header, m_spacer, m_track, m_thumb;
    std::vector<row_parts> m_v_rows;
};
