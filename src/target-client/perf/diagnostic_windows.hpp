#pragma once

#include "perf/timeline.hpp"
#include "ui/dom_interaction.hpp"
#include "ui/floating_window.hpp"

class diagnostic_windows {
public:
    auto update(perf_timeline& timeline, input::controls& input, glm::vec2 viewport, const graphics::unifont_atlas& atlas) -> void;
    auto tree() noexcept -> dom_tree& { return m_tree; }
    auto canvas() const noexcept -> const ui_canvas& { return m_canvas; }
    auto wz_consumed_input() const noexcept -> bool { return m_consumed_input; }
    auto wz_pointer_over(glm::vec2 point) const noexcept -> bool;

private:
    struct toolbar {
        handle_dom_node root, record, stop, fit, cpu, gpu, queue, depth_less, depth, depth_more, depth_all;
    };

    auto rebuild(perf_timeline& timeline) -> void;
    auto cancel_drags() -> void;
    auto update_toolbar(const perf_timeline& timeline, const input::controls& input) -> void;
    auto render_logs(ui_rect bounds, glm::vec2 mouse, float wheel, bool wz_press, bool wz_down, bool pointer_over_logs) -> std::optional<log_position>;

    dom_tree              m_tree;
    dom_interaction_state m_interaction;
    floating_window       m_profiler, m_log, m_merged;
    toolbar               m_toolbar;
    ui_canvas             m_canvas;
    std::vector<log_item> m_items;
    scroll_bar            m_log_scroll;
    std::uint64_t         m_revision{};
    std::size_t           m_rows_from_end{};
    bool                  m_joined{};
    bool                  m_logs_closed{}; // Until the diagnostics are next opened.
    bool                  m_rebuild{};
    bool                  m_consumed_input{};
    bool                  m_pointer_claimed{};
    bool                  m_depth_less{}, m_depth_more{}, m_depth_all{};
};
