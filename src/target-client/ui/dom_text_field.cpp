#include "ui/dom_text_field.hpp"
#include "input/controls.hpp"

namespace {
auto wz_space(char32_t codepoint) -> bool {
    return codepoint == U' ' || codepoint == U'　';
}

auto wz_control(char32_t codepoint) -> bool {
    return codepoint < 0x20 || (codepoint >= 0x7f && codepoint < 0xa0) || (codepoint >= 0xd800 && codepoint < 0xe000) || codepoint > 0x10ffff;
}

auto word_start(std::u32string_view text, size_t index) -> size_t {
    while (index > 0 && wz_space(text[index - 1]))
        --index;
    while (index > 0 && !wz_space(text[index - 1]))
        --index;
    return index;
}

auto word_end(std::u32string_view text, size_t index) -> size_t {
    while (index < text.size() && !wz_space(text[index]))
        ++index;
    while (index < text.size() && wz_space(text[index]))
        ++index;
    return index;
}

auto marker(dom_tree& tree, handle_dom_node parent, glm::vec4 color) -> handle_dom_node {
    return tree.create_box({.position = glm::vec2{}, .width_mode = dom_size_mode::fixed, .height_mode = dom_size_mode::fixed, .background_color = color}, parent);
}

auto set_rect(dom_tree& tree, handle_dom_node handle, glm::vec2 position, glm::vec2 size) -> void {
    if (dom_node* p_node = tree.get(handle)) {
        p_node->computed_position = position;
        p_node->computed_size     = size;
    }
}
}

auto dom_text_field::create(dom_tree& tree, handle_dom_node parent, const graphics::unifont_atlas& atlas, dom_style style) -> handle_dom_node {
    m_p_tree           = &tree;
    m_p_atlas          = &atlas;
    style.height_mode  = dom_size_mode::fixed;
    style.height       = ui_theme::k_button_height;
    style.padding_left = style.padding_right = ui_theme::k_button_padding_x;
    style.padding_top = style.padding_bottom = ui_theme::k_button_padding_y;
    style.background_color                   = ui_theme::k_inset;
    style.highlight_color                    = ui_theme::k_button;
    style.wz_focusable                       = true;
    style.wz_clip                            = true;
    m_box                                    = tree.create_box(style, parent);
    m_selection                              = marker(tree, m_box, ui_theme::k_selected);
    m_text_node                              = tree.create_text({}, {.warn_fractional_glyphs = true}, {.position = glm::vec2{}, .width_mode = dom_size_mode::fixed, .width = 1e6f}, m_box);
    m_caret_node                             = marker(tree, m_box, ui_theme::k_text);

    auto& box            = *tree.get(m_box);
    box.focus_scope      = static_cast<int>(input::scope_id::text);
    box.on_layout        = [this] { place(); };
    box.on_focused_input = [this](input::controls& input) { edit(input); };
    box.on_drag_start    = [this](glm::vec2 pointer) {
        m_caret = m_anchor = index_at(pointer.x);
        m_moved            = std::chrono::steady_clock::now();
        place();
    };
    box.on_drag_move = [this](glm::vec2 pointer, glm::vec2) {
        m_caret = index_at(pointer.x);
        m_moved = std::chrono::steady_clock::now();
        place();
    };
    return m_box;
}

auto dom_text_field::set_text(std::u32string_view value) -> void {
    m_text.assign(value.substr(0, max_length));
    m_caret = m_anchor = m_text.size();
    place();
}

auto dom_text_field::width(std::u32string_view text) const -> float {
    float total{};
    for (const char32_t codepoint : text)
        total += m_p_atlas->glyph(codepoint).advance * ui_theme::k_glyph_height;
    return total;
}

auto dom_text_field::origin() const -> glm::vec2 {
    const dom_node* p_box = m_p_tree->get(m_box);
    return p_box ? p_box->computed_position + glm::vec2{p_box->style.padding_left, p_box->style.padding_top} : glm::vec2{};
}

auto dom_text_field::index_at(float x) const -> size_t {
    float edge = origin().x - m_scroll;
    for (size_t i = 0; i < m_text.size(); ++i) {
        const float advance = width(std::u32string_view{m_text}.substr(i, 1));
        if (x < edge + advance / 2)
            return i;
        edge += advance;
    }
    return m_text.size();
}

auto dom_text_field::erase(size_t from, size_t to) -> bool {
    if (from >= to)
        return false;
    m_text.erase(from, to - from);
    m_caret = m_anchor = from;
    return true;
}

auto dom_text_field::insert(std::u32string_view value) -> bool {
    std::u32string accepted;
    for (char32_t codepoint : value) {
        if (wz_control(codepoint))
            continue;
        if (filter)
            codepoint = filter(codepoint);
        if (codepoint)
            accepted.push_back(codepoint);
    }
    if (accepted.empty())
        return false;
    erase(std::min(m_caret, m_anchor), std::max(m_caret, m_anchor));
    accepted.resize(std::min(accepted.size(), max_length - std::min(max_length, m_text.size())));
    m_text.insert(m_caret, accepted);
    m_caret = m_anchor = m_caret + accepted.size();
    return true;
}

auto dom_text_field::edit(input::controls& input) -> void {
    using input::act;
    const bool wz_extend  = input.active(act::text_extend);
    const auto selection  = [&] { return std::pair{std::min(m_caret, m_anchor), std::max(m_caret, m_anchor)}; };
    const auto selected   = [&] { return std::u32string{std::u32string_view{m_text}.substr(selection().first, selection().second - selection().first)}; };
    bool       wz_changed = false;
    bool       wz_moved   = false;
    const auto move       = [&](act action, auto target) {
        for (int count = input.count(action); count > 0; --count) {
            m_caret = target();
            if (!wz_extend)
                m_anchor = m_caret;
            wz_moved = true;
        }
    };
    // Without Shift, a step left or right first collapses the selection to that side.
    move(act::text_left, [&] { return !wz_extend && m_caret != m_anchor ? selection().first : m_caret - (m_caret > 0); });
    move(act::text_right, [&] { return !wz_extend && m_caret != m_anchor ? selection().second : std::min(m_text.size(), m_caret + 1); });
    move(act::text_word_left, [&] { return word_start(m_text, m_caret); });
    move(act::text_word_right, [&] { return word_end(m_text, m_caret); });
    move(act::text_home, [] { return size_t{}; });
    move(act::text_end, [&] { return m_text.size(); });
    if (input.fired(act::text_select_all)) {
        m_anchor = 0;
        m_caret  = m_text.size();
        wz_moved = true;
    }
    const auto remove = [&](act action, auto range) {
        for (int count = input.count(action); count > 0; --count) {
            const auto [from, to]  = m_caret != m_anchor ? selection() : range();
            wz_changed            |= erase(from, to);
        }
    };
    remove(act::text_backspace, [&] { return std::pair{m_caret - (m_caret > 0), m_caret}; });
    remove(act::text_delete, [&] { return std::pair{m_caret, std::min(m_text.size(), m_caret + 1)}; });
    remove(act::text_backspace_word, [&] { return std::pair{word_start(m_text, m_caret), m_caret}; });
    remove(act::text_delete_word, [&] { return std::pair{m_caret, word_end(m_text, m_caret)}; });
    if ((input.fired(act::text_copy) || input.fired(act::text_cut)) && m_caret != m_anchor)
        input.set_clipboard(selected());
    if (input.fired(act::text_cut))
        wz_changed |= erase(selection().first, selection().second);
    if (input.fired(act::text_paste))
        wz_changed |= insert(input.clipboard());
    wz_changed |= insert(input.typed());
    if (wz_changed || wz_moved)
        m_moved = std::chrono::steady_clock::now();
    if (wz_changed && on_change)
        on_change();
    place();
    input.set_text_input(input::text_caret{m_caret_position, ui_theme::k_glyph_height});
    if (input.fired(act::text_submit) && on_submit)
        on_submit();
}

auto dom_text_field::place() -> void {
    if (!m_p_tree)
        return;
    auto&     tree  = *m_p_tree;
    dom_node* p_box = tree.get(m_box);
    dom_node* p_raw = tree.get(m_text_node);
    if (!p_box || !p_raw)
        return;
    const bool wz_focused         = p_box->wz_focused;
    m_caret                       = std::min(m_caret, m_text.size());
    m_anchor                      = std::min(m_anchor, m_text.size());
    const float    glyph          = ui_theme::k_glyph_height;
    const auto     start          = origin();
    const float    view           = std::max(0.0f, p_box->computed_size.x - p_box->style.padding_left - p_box->style.padding_right);
    const bool     wz_placeholder = m_text.empty();
    std::u32string shown          = wz_placeholder ? placeholder : m_text;
    const float    caret_x        = width(std::u32string_view{shown}.substr(0, wz_placeholder ? 0 : m_caret));
    const float    full           = width(shown);
    // Keep the caret in view, with room for it after the last character.
    m_scroll                      = std::max(std::min(m_scroll, caret_x), caret_x + 1 - view);
    m_scroll                      = std::round(std::clamp(m_scroll, 0.0f, std::max(0.0f, (wz_placeholder ? 0.0f : full) + 1 - view)));

    p_raw->text              = shown;
    p_raw->text_style.color  = wz_placeholder ? ui_theme::k_text_muted : ui_theme::k_text;
    p_raw->computed_position = start - glm::vec2{m_scroll, 0};
    p_raw->computed_size     = {full, glyph};
    p_raw->v_computed_lines  = {
        {.begin = 0, .end = static_cast<std::uint32_t>(shown.size()), .width = full}
    };

    const auto [selection_from, selection_to] = std::pair{std::min(m_caret, m_anchor), std::max(m_caret, m_anchor)};
    if (wz_focused && selection_from != selection_to) {
        const std::u32string_view text{shown};
        const float               left = width(text.substr(0, selection_from));
        set_rect(tree, m_selection, start + glm::vec2{left - m_scroll, 0}, {width(text.substr(selection_from, selection_to - selection_from)), glyph});
    } else
        set_rect(tree, m_selection, start, {});

    m_caret_position    = start + glm::vec2{caret_x - m_scroll, 0};
    const auto since    = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - m_moved).count();
    const bool wz_caret = wz_focused && since % 1000 < 600;
    set_rect(tree, m_caret_node, m_caret_position, wz_caret ? glm::vec2{1, glyph} : glm::vec2{});
}
