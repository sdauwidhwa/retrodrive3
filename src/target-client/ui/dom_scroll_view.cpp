#include "ui/dom_scroll_view.hpp"
#include "ui/dom_layout.hpp"
#include "ui/dom_widgets.hpp"

auto dom_scroll_view::create(dom_tree& tree, handle_dom_node parent, dom_style style) -> handle_dom_node {
    m_p_tree          = &tree;
    m_bar.wz_dragging = false;
    const auto root   = dom_row(tree, parent, style);
    m_viewport        = tree.create_box({.flex_grow = 1, .wz_clip = true}, root);
    m_content         = tree.create_box({.position = glm::vec2{}}, m_viewport);
    m_track           = tree.create_box({.width_mode = dom_size_mode::fixed, .width = ui_theme::k_scroll_width, .flex_shrink = 0}, root);
    m_thumb           = tree.create_box({.position = glm::vec2{}, .width_mode = dom_size_mode::fixed, .width = ui_theme::k_scroll_width, .height_mode = dom_size_mode::fixed}, m_track);

    tree.get(root)->on_layout      = [this] { place(); };
    tree.get(m_viewport)->on_wheel = [this](float notches) {
        const auto [content, view] = extent();
        m_bar.wheel(notches, step, content, view);
        place();
    };
    auto& track         = *tree.get(m_track);
    track.on_drag_start = [this](glm::vec2 pointer) {
        m_bar.wz_dragging = true;
        drag(pointer);
    };
    track.on_drag_move = [this](glm::vec2 pointer, glm::vec2) { drag(pointer); };
    track.on_drag_end  = [this](glm::vec2) { m_bar.wz_dragging = false; };
    return root;
}

auto dom_scroll_view::extent() const -> heights {
    const dom_node* p_viewport = m_p_tree->get(m_viewport);
    const dom_node* p_content  = m_p_tree->get(m_content);
    return p_viewport && p_content ? heights{p_content->computed_size.y, p_viewport->computed_size.y} : heights{};
}

auto dom_scroll_view::drag(glm::vec2 pointer) -> void {
    if (const dom_node* p_track = m_p_tree->get(m_track)) {
        const auto [content, view] = extent();
        m_bar.drag(pointer.y, {p_track->computed_position, p_track->computed_size}, content, view);
        place();
    }
}

auto dom_scroll_view::place() -> void {
    dom_node* p_viewport = m_p_tree->get(m_viewport);
    dom_node* p_content  = m_p_tree->get(m_content);
    dom_node* p_track    = m_p_tree->get(m_track);
    dom_node* p_thumb    = m_p_tree->get(m_thumb);
    if (!p_viewport || !p_content || !p_track || !p_thumb)
        return;
    const auto [content, view] = extent();
    m_bar.clamp(content, view);
    m_bar.offset              = std::round(m_bar.offset); // Whole pixels keep glyphs crisp.
    p_content->style.position = glm::vec2{0, -m_bar.offset};
    dom_layout_detail::shift_subtree(*m_p_tree, m_content, p_viewport->computed_position + *p_content->style.position - p_content->computed_position);

    const ui_rect track{p_track->computed_position, p_track->computed_size};
    const bool    wz_bar            = scroll_bar::range(content, view) > 0;
    const auto    thumb             = m_bar.thumb(track, content, view);
    p_track->style.background_color = wz_bar ? ui_theme::k_inset : glm::vec4{};
    p_thumb->style.background_color = wz_bar ? ui_theme::k_scroll_thumb : glm::vec4{};
    p_thumb->style.position         = thumb.position - track.position;
    p_thumb->style.height           = thumb.size.y;
    p_thumb->computed_position      = thumb.position;
    p_thumb->computed_size          = thumb.size;
}
