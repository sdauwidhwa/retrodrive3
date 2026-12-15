#pragma once

#include "graphics/cpu/text.hpp"
#include "ui/dom_node.hpp"
#include <chrono>

// A single-line text box, like an HTML <input>. A click places the caret and a drag selects. While
// it holds focus it takes typed text, input method results included, and the text.* actions move
// the caret by character or word, extend the selection with Shift, delete, use the clipboard and
// submit. The text lives here and survives the nodes being rebuilt; key the box to keep focus.
class dom_text_field {
public:
    std::u32string                    placeholder;
    size_t                            max_length{64}; // Code points.
    // Maps each typed or pasted character; zero drops it.
    std::function<char32_t(char32_t)> filter;
    std::function<void()>             on_change, on_submit;

    auto create(dom_tree& tree, handle_dom_node parent, const graphics::unifont_atlas& atlas, dom_style style = {}) -> handle_dom_node;
    auto text() const noexcept -> const std::u32string& { return m_text; }
    // Puts the caret at the end; on_change is not called.
    auto set_text(std::u32string_view value) -> void;

private:
    auto edit(input::controls& input) -> void;
    auto place() -> void;
    auto insert(std::u32string_view value) -> bool;
    auto erase(size_t from, size_t to) -> bool;
    auto index_at(float x) const -> size_t;
    auto width(std::u32string_view text) const -> float;
    auto origin() const -> glm::vec2;

    dom_tree*                             m_p_tree{};
    const graphics::unifont_atlas*        m_p_atlas{};
    handle_dom_node                       m_box, m_selection, m_text_node, m_caret_node;
    std::u32string                        m_text;
    size_t                                m_caret{}, m_anchor{};
    float                                 m_scroll{};
    glm::vec2                             m_caret_position{};
    std::chrono::steady_clock::time_point m_moved;
};
