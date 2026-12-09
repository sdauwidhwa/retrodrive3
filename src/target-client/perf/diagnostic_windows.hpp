#pragma once

#include "perf/timeline.hpp"
#include "ui/dom_interaction.hpp"
#include "ui/floating_window.hpp"

class diagnostic_windows {
public:
    auto update(perf_timeline& timeline, const input_state& input, glm::vec2 viewport, const graphics::unifont_atlas& atlas, const ui_action_map& actions) -> perf_timeline::action;
    auto tree() noexcept -> dom_tree& { return m_tree; }
    auto canvas() const noexcept -> const ui_canvas& { return m_canvas; }
    auto wz_consumed_input() const noexcept -> bool { return m_consumed_input; }
    auto wz_pointer_over(glm::vec2 point) const noexcept -> bool;

private:
    auto rebuild() -> void;
    auto layout(glm::vec2 viewport, const graphics::unifont_atlas& atlas) -> void;
    auto render_logs(ui_rect bounds, const input_state& input, bool pointer_over_logs) -> std::optional<log_position>;

    dom_tree              m_tree;
    dom_interaction_state m_interaction;
    floating_window       m_profiler, m_log, m_merged;
    ui_canvas             m_canvas;
    std::vector<log_item> m_items;
    std::uint64_t         m_revision{};
    std::size_t           m_rows_from_end{};
    bool                  m_joined{};
    bool                  m_rebuild{};
    bool                  m_consumed_input{};
    bool                  m_pointer_claimed{};
};
