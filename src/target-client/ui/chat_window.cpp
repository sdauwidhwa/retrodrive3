#include "ui/chat_window.hpp"
#include "ui/dom_widgets.hpp"
#include "utils/utf8.hpp"

namespace {
auto line_color(bool wz_server) -> glm::vec4 { return wz_server ? ui_theme::k_text_muted : ui_theme::k_text; }
}

auto chat_window::add(const net::chat_line& line, std::chrono::steady_clock::time_point now) -> void {
    m_lines.push_back({line.sender ? fmt::format("{}: {}", line.sender_name, line.text) : line.text, line.sender == 0, now});
    if (m_lines.size() > k_lines_kept)
        m_lines.pop_front();
    ++m_added;
}

auto chat_window::focus_line() -> void {
    open           = true;
    m_focus_frames = 2;
}

auto chat_window::prepare(dom_tree& tree, handle_dom_node parent, const graphics::unifont_atlas& atlas, glm::vec2 extent, dom_interaction_state& interaction) -> void {
    if (m_window.bounds.size == glm::vec2{}) {
        m_window.bounds = {
            {16, std::max(80.0f, extent.y - 460)},
            {480, 300}
        };
        m_window.minimum = {300, 180};
    }
    if (!interaction.wz_dragging())
        m_window.cancel_drag();
    if (!tree.get(m_window.frame())) {
        m_window.raise();
        m_window.create(tree, parent, U"Chat", std::nullopt, {.on_close = [this] { open = false; }});
        const auto panel = dom_panel(tree, m_window.content(), {.flex_grow = 1, .gap = ui_theme::k_gap});
        m_list.create(tree, panel, {.flex_grow = 1});
        tree.get(m_list.content())->style.gap = 2;
        m_field.placeholder                   = U"Say something; Enter sends it";
        m_field.max_length                    = net::k_chat_text_bytes_maximum / 4; // Code points of up to four bytes.
        m_field.on_submit                     = [this] {
            auto       text  = to_utf8(m_field.text());
            const auto first = text.find_first_not_of(' ');
            text             = first == std::string::npos ? std::string{} : text.substr(first, text.find_last_not_of(' ') - first + 1);
            if (net::valid_chat_text(text))
                said = std::move(text);
            m_field.set_text(U"");
            open = false;
        };
        m_field_box                = m_field.create(tree, panel, atlas, {});
        tree.get(m_field_box)->key = dom_key("chat_line");
        m_listed                   = 0;
    }
    if (m_listed != m_added)
        fill(tree);
    if (m_focus_frames && --m_focus_frames == 0)
        interaction.set_focus(tree, m_field_box);
    m_window.layout(tree, extent);
}

auto chat_window::fill(dom_tree& tree) -> void {
    const auto list = m_list.content();
    dom_clear_children(tree, list);
    if (m_lines.empty())
        tree.create_text(U"Nothing said yet.", {.color = ui_theme::k_text_muted}, {}, list);
    for (const auto& line : m_lines)
        tree.create_text(to_u32string(line.text), {.color = line_color(line.wz_server)}, {}, list);
    m_list.scroll_to_bottom();
    m_listed = m_added;
}

auto chat_window::hide(dom_tree& tree, dom_interaction_state& interaction) -> void {
    m_focus_frames = 0;
    if (!tree.get(m_window.frame()))
        return;
    interaction.reset(tree);
    tree.destroy(m_window.frame());
    m_window.cancel_drag();
}

auto chat_window::prepare_recent(dom_tree& tree, handle_dom_node parent, glm::vec2 bottom_left, std::chrono::steady_clock::time_point now) -> void {
    size_t count = 0;
    while (count < std::min(k_recent_lines, m_lines.size()) && now - m_lines[m_lines.size() - 1 - count].received < k_recent)
        ++count;
    if (open || count == 0) {
        if (tree.get(m_recent))
            tree.destroy(m_recent);
        m_recent       = {};
        m_recent_shown = {};
        return;
    }
    if (!tree.get(m_recent) || m_recent_shown != std::pair{m_added, count}) {
        if (tree.get(m_recent))
            tree.destroy(m_recent);
        m_recent = tree.create_box({.position = glm::vec2{}, .width_mode = dom_size_mode::fixed, .width = k_recent_width, .gap = 2}, parent);
        for (size_t i = m_lines.size() - count; i < m_lines.size(); ++i)
            tree.create_text(to_u32string(m_lines[i].text), {.color = line_color(m_lines[i].wz_server)}, {}, m_recent);
        m_recent_shown = {m_added, count};
    }
    auto& box          = *tree.get(m_recent);
    box.style.position = glm::vec2{bottom_left.x, bottom_left.y - box.computed_size.y};
}
