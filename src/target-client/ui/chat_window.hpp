#pragma once

#include "network/protocol.hpp"
#include "ui/dom_interaction.hpp"
#include "ui/dom_scroll_view.hpp"
#include "ui/dom_text_field.hpp"
#include "ui/floating_window.hpp"
#include <chrono>
#include <deque>

// Chat with every player on the server, and the server's own notices (docs/main.md#chat). Opening
// it focuses the line being written; submitting sends the line and closes it. While it is closed,
// the last lines received show in the HUD for a few seconds and let the pointer through.
class chat_window {
public:
    bool                       open{};
    std::optional<std::string> said; // Taken by the host, which sends it.

    auto add(const net::chat_line& line, std::chrono::steady_clock::time_point now) -> void;
    // Opens the window if needed and focuses the line being written.
    auto focus_line() -> void;
    auto prepare(dom_tree& tree, handle_dom_node parent, const graphics::unifont_atlas& atlas, glm::vec2 extent, dom_interaction_state& interaction) -> void;
    // Removes the window from the tree while closed.
    auto hide(dom_tree& tree, dom_interaction_state& interaction) -> void;
    // Recent lines, stacked upward from bottom_left, only while the window is closed.
    auto prepare_recent(dom_tree& tree, handle_dom_node parent, glm::vec2 bottom_left, std::chrono::steady_clock::time_point now) -> void;
    auto window() const -> const floating_window& { return m_window; }

private:
    struct received_line {
        std::string                           text;
        bool                                  wz_server{};
        std::chrono::steady_clock::time_point received;
    };
    static constexpr size_t               k_lines_kept   = 200;
    static constexpr size_t               k_recent_lines = 6;
    static constexpr std::chrono::seconds k_recent{10};
    static constexpr float                k_recent_width = 480;

    auto fill(dom_tree& tree) -> void;

    std::deque<received_line>   m_lines;
    uint64_t                    m_added{}, m_listed{};
    std::pair<uint64_t, size_t> m_recent_shown{};
    floating_window             m_window;
    dom_scroll_view             m_list;
    dom_text_field              m_field;
    handle_dom_node             m_field_box, m_recent;
    // Focus waits a frame, so the key that opened the window is not typed into the line.
    int                         m_focus_frames{};
};
