#include "ui/dom_table.hpp"
#include "ui/dom_layout.hpp"
#include "ui/dom_widgets.hpp"

namespace {
constexpr float     k_line{1}, k_freeze_line{2}, k_cell_padding_x{4}, k_cell_padding_y{2};
// The body's vertical scroll bar and the gap before it, which the header and the horizontal bar
// leave free so their columns line up with the body's.
constexpr float     k_vertical_bar = ui_theme::k_scroll_width + ui_theme::k_gap;
constexpr glm::vec4 k_line_color = ui_theme::k_background, k_header_color = ui_theme::k_title_bar, k_frozen_color = ui_theme::k_inset, k_cell_color = ui_theme::k_panel;

// scroll_bar measures along y.
auto transposed(ui_rect rect) -> ui_rect { return {
    {rect.position.y, rect.position.x},
    {rect.size.y,     rect.size.x    }
 }; }
}

auto dom_table::create(dom_tree& tree, handle_dom_node parent, dom_style style) -> handle_dom_node {
    m_p_tree          = &tree;
    m_bar.wz_dragging = false;
    m_v_rows.clear();
    const auto root = tree.create_box(style, parent);
    m_header        = tree.create_box({.padding_right = k_vertical_bar}, root);
    m_body.create(tree, root, {.flex_grow = 1});
    const auto bar = tree.create_box({.stack_direction = dom_stack_direction::row}, root);
    m_spacer       = tree.create_box({.width_mode = dom_size_mode::fixed, .flex_shrink = 0}, bar);
    m_track        = tree.create_box({.height_mode = dom_size_mode::fixed, .height = ui_theme::k_scroll_width, .flex_grow = 1}, bar);
    tree.create_box({.width_mode = dom_size_mode::fixed, .width = k_vertical_bar, .flex_shrink = 0}, bar);
    m_thumb = tree.create_box({.position = glm::vec2{}, .width_mode = dom_size_mode::fixed, .height_mode = dom_size_mode::fixed, .height = ui_theme::k_scroll_width}, m_track);

    tree.get(root)->on_layout = [this] { place(); };
    const auto wheel          = [this](float notches) {
        m_bar.offset -= notches * step;
        place();
    };
    tree.get(m_header)->on_wheel = wheel;
    auto& track                  = *tree.get(m_track);
    track.on_wheel               = wheel;
    track.on_drag_start          = [this](glm::vec2 pointer) {
        m_bar.wz_dragging = true;
        drag(pointer);
    };
    track.on_drag_move = [this](glm::vec2 pointer, glm::vec2) { drag(pointer); };
    track.on_drag_end  = [this](glm::vec2) { m_bar.wz_dragging = false; };
    return root;
}

auto dom_table::reset(std::vector<float> v_column_widths, size_t frozen_columns) -> void {
    auto& tree = *m_p_tree;
    m_v_widths = std::move(v_column_widths);
    m_frozen   = std::min(frozen_columns, m_v_widths.size());
    m_v_rows.clear();
    dom_clear_children(tree, m_header);
    dom_clear_children(tree, m_body.content());
    if (dom_node* p_spacer = tree.get(m_spacer))
        p_spacer->style.width = m_frozen ? span(0, m_frozen) - k_line + k_freeze_line : 0;
}

// Each column with the line after it.
auto dom_table::span(size_t begin, size_t end) const -> float {
    float width{};
    for (auto c = begin; c < end; ++c)
        width += m_v_widths[c] + k_line;
    return width;
}

auto dom_table::column_offset(size_t column) const -> float { return span(m_frozen, std::max(column, m_frozen)); }

auto dom_table::scroll_to_start() noexcept -> void {
    m_bar.offset = 0;
    m_body.scroll_to_top();
}

auto dom_table::add_parts(handle_dom_node parent, bool wz_header, bool wz_cells, float scrolling_width) -> row_parts {
    auto&      tree       = *m_p_tree;
    const auto background = [&](glm::vec4 free) { return wz_cells ? k_line_color : free; };
    const auto row        = tree.create_box({.padding_bottom = wz_header ? k_freeze_line : k_line, .stack_direction = dom_stack_direction::row}, parent);
    const auto frozen     = tree.create_box({.width_mode = dom_size_mode::fixed, .width = m_frozen ? span(0, m_frozen) - k_line + k_freeze_line : 0, .padding_right = m_frozen ? k_freeze_line : 0, .stack_direction = dom_stack_direction::row, .gap = k_line, .flex_shrink = 0, .background_color = background(k_frozen_color)}, row);
    const auto clip       = tree.create_box({.flex_grow = 1, .wz_clip = true}, row);
    const auto strip      = tree.create_box({.width_mode = dom_size_mode::fixed, .width = scrolling_width > 0 ? scrolling_width : span(m_frozen, m_v_widths.size()), .padding_right = wz_cells ? k_line : 0, .stack_direction = dom_stack_direction::row, .gap = k_line, .flex_shrink = 0, .background_color = background(k_cell_color)}, clip);
    m_v_rows.push_back({row, frozen, strip, wz_cells});
    if (!wz_cells)
        return m_v_rows.back();
    for (size_t c = 0; c < m_v_widths.size(); ++c) {
        const auto color = wz_header ? k_header_color : c < m_frozen ? k_frozen_color
                                                                     : k_cell_color;
        tree.create_box({.width_mode = dom_size_mode::fixed, .width = m_v_widths[c], .padding_left = k_cell_padding_x, .padding_right = k_cell_padding_x, .padding_top = k_cell_padding_y, .padding_bottom = k_cell_padding_y, .stack_direction = dom_stack_direction::row, .gap = ui_theme::k_gap, .flex_shrink = 0, .background_color = color}, c < m_frozen ? frozen : strip);
    }
    return m_v_rows.back();
}

auto dom_table::add_header_row() -> std::vector<handle_dom_node> {
    const auto parts = add_parts(m_header, true, true, 0);
    auto       cells = m_p_tree->get(parts.frozen)->v_children;
    std::ranges::copy(m_p_tree->get(parts.strip)->v_children, std::back_inserter(cells));
    return cells;
}

auto dom_table::add_row() -> std::vector<handle_dom_node> {
    const auto parts = add_parts(m_body.content(), false, true, 0);
    auto       cells = m_p_tree->get(parts.frozen)->v_children;
    std::ranges::copy(m_p_tree->get(parts.strip)->v_children, std::back_inserter(cells));
    return cells;
}

auto dom_table::add_free_row(float scrolling_width) -> std::pair<handle_dom_node, handle_dom_node> {
    const auto parts = add_parts(m_body.content(), false, false, scrolling_width);
    return {parts.frozen, parts.strip};
}

// After layout: stretches the parts and cells of each row to its height, then scrolls sideways.
auto dom_table::place() -> void {
    auto& tree = *m_p_tree;
    float content{}, view{};
    for (const auto& parts : m_v_rows) {
        const dom_node* p_row    = tree.get(parts.row);
        dom_node*       p_frozen = tree.get(parts.frozen);
        dom_node*       p_strip  = tree.get(parts.strip);
        dom_node*       p_clip   = p_strip ? tree.get(p_strip->parent) : nullptr;
        if (!p_row || !p_frozen || !p_clip)
            continue;
        const float height = p_row->computed_size.y;
        for (dom_node* p_part : {p_frozen, p_clip, p_strip})
            p_part->computed_size.y = height;
        if (parts.wz_cells)
            for (const dom_node* p_part : {p_frozen, p_strip})
                for (const auto cell : p_part->v_children)
                    if (dom_node* p_cell = tree.get(cell))
                        p_cell->computed_size.y = height - p_row->style.padding_bottom;
        content = std::max(content, p_strip->computed_size.x);
        view    = p_clip->computed_size.x;
    }
    m_bar.clamp(content, view);
    m_bar.offset = std::round(m_bar.offset); // Whole pixels keep glyphs crisp.
    for (const auto& parts : m_v_rows)
        if (const dom_node* p_strip = tree.get(parts.strip))
            if (const dom_node* p_clip = tree.get(p_strip->parent))
                dom_layout_detail::shift_subtree(tree, parts.strip, {p_clip->computed_position.x - m_bar.offset - p_strip->computed_position.x, 0});

    dom_node* p_track = tree.get(m_track);
    dom_node* p_thumb = tree.get(m_thumb);
    if (!p_track || !p_thumb)
        return;
    const ui_rect track{p_track->computed_position, p_track->computed_size};
    const bool    wz_bar            = scroll_bar::range(content, view) > 0;
    const auto    thumb             = transposed(m_bar.thumb(transposed(track), content, view));
    p_track->style.background_color = wz_bar ? ui_theme::k_inset : glm::vec4{};
    p_thumb->style.background_color = wz_bar ? ui_theme::k_scroll_thumb : glm::vec4{};
    p_thumb->style.position         = thumb.position - track.position;
    p_thumb->style.width            = thumb.size.x;
    p_thumb->computed_position      = thumb.position;
    p_thumb->computed_size          = thumb.size;
}

auto dom_table::drag(glm::vec2 pointer) -> void {
    const dom_node* p_track = m_p_tree->get(m_track);
    if (!p_track)
        return;
    float content{}, view{};
    for (const auto& parts : m_v_rows)
        if (const dom_node* p_strip = m_p_tree->get(parts.strip)) {
            content = std::max(content, p_strip->computed_size.x);
            view    = m_p_tree->get(p_strip->parent)->computed_size.x;
        }
    m_bar.drag(pointer.x, transposed({p_track->computed_position, p_track->computed_size}), content, view);
    place();
}
