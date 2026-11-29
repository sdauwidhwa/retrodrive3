#include "perf/timeline.hpp"
#include "input/input_state.hpp"
#include "perf/zone_marker.hpp"

#include <GLFW/glfw3.h>
#include <cmath>
#include <queue>
#include <tuple>

namespace {
constexpr float     k_row_height  = 20.0f;
constexpr float     k_lane_header = 23.0f;
constexpr float     k_lane_gap    = 8.0f;
constexpr glm::vec4 k_background{0.035f, 0.045f, 0.065f, 1.0f};
constexpr glm::vec4 k_panel{0.075f, 0.09f, 0.125f, 1.0f};
constexpr glm::vec4 k_muted{0.52f, 0.60f, 0.70f, 1.0f};

auto time_ms(std::chrono::steady_clock::duration duration) -> double {
    return std::chrono::duration<double, std::milli>(duration).count();
}
auto event_color(const zone_event& event) -> glm::vec4 {
    std::uint32_t hash = 2166136261u;
    for (const unsigned char value : std::string_view{event.name ? event.name : ""})
        hash = (hash ^ value) * 16777619u;
    if (event.kind == zone_kind::cpu_wait)
        return {0.83f, 0.53f, 0.21f, 1.0f};
    if (event.kind == zone_kind::task_queue)
        return {0.38f, 0.49f, 0.65f, 1.0f};
    if (event.kind == zone_kind::gpu) {
        constexpr std::array colors{
            glm::vec4{0.49f, 0.48f, 0.88f, 1},
            glm::vec4{0.37f, 0.59f, 0.82f, 1},
            glm::vec4{0.62f, 0.52f, 0.82f, 1}
        };
        return colors[hash % colors.size()];
    }
    constexpr std::array colors{
        glm::vec4{0.24f, 0.67f, 0.64f, 1},
        glm::vec4{0.39f, 0.62f, 0.85f, 1},
        glm::vec4{0.61f, 0.53f, 0.78f, 1},
        glm::vec4{0.44f, 0.68f, 0.43f, 1},
        glm::vec4{0.70f, 0.49f, 0.64f, 1},
        glm::vec4{0.34f, 0.64f, 0.77f, 1}
    };
    return colors[hash % colors.size()];
}
} // namespace

auto perf_timeline::set_capture(std::shared_ptr<const perf_capture_snapshot> capture) -> void {
    m_capture = std::move(capture);
    m_lane_view.reset();
    m_hits.clear();
    m_lanes.clear();
    m_max_depth = 1;
    m_selected.reset();
    m_log_position_changed = true;
    m_dragging           = false;
    m_scrollbar_dragging = false;
    m_scroll             = 0;
    m_total_ms           = m_capture ? std::max(0.001, time_ms(m_capture->end - m_capture->start)) : 0.001;
    fit();
    if (!m_capture)
        return;
    for (std::size_t thread_index = 0; thread_index < m_capture->threads.size(); ++thread_index) {
        const auto&                thread = m_capture->threads[thread_index];
        std::vector<std::uint32_t> depths(thread.events.size(), 0);
        std::vector<double>        children(thread.events.size(), 0);
        const bool                 main = thread.name.find("main") != std::string::npos || std::ranges::any_of(thread.events, [](const auto& event) {
                              return event.context.kind == perf_execution_kind::frame && event.kind == zone_kind::cpu;
                                          });
        for (std::size_t i = 0; i < thread.events.size(); ++i) {
            const auto& event = thread.events[i];
            if (event.parent_event && event.parent_event <= i) {
                depths[i]                         = depths[event.parent_event - 1] + 1;
                children[event.parent_event - 1] += std::max(0.0, time_ms(event.end - event.start));
            }
        }
        for (int kind = 0; kind < 3; ++kind) {
            lane current;
            current.thread = thread_index;
            current.kind   = kind;
            current.main   = main;
            current.name   = fmt::format("{} #{} / {}", thread.name, thread.id, kind == 0 ? "CPU" : kind == 1 ? "GPU ~"
                                                                                                              : "Queue");
            for (std::size_t i = 0; i < thread.events.size(); ++i) {
                const auto& event      = thread.events[i];
                const int   event_kind = event.kind == zone_kind::gpu ? 1 : event.kind == zone_kind::task_queue ? 2
                                                                                                                : 0;
                if (event_kind != kind || event.start >= m_capture->end)
                    continue;
                const double first = std::clamp(time_ms(event.start - m_capture->start), 0.0, m_total_ms);
                const double last  = std::clamp(time_ms(event.end - m_capture->start), first, m_total_ms);
                current.events.push_back({thread_index, i, first, last, std::max(0.0, last - first - children[i]), kind == 0 ? depths[i] : 0});
                if (kind == 0)
                    current.rows = std::max(current.rows, depths[i] + 1);
            }
            if (current.events.empty())
                continue;
            if (kind == 0)
                m_max_depth = std::max(m_max_depth, current.rows);
            std::sort(current.events.begin(), current.events.end(), [](const auto& a, const auto& b) {
                return a.start_ms != b.start_ms ? a.start_ms < b.start_ms : a.end_ms > b.end_ms;
            });
            if (kind != 0) {
                // GPU nesting and overlapping async queue spans get separate rows. They never
                // become frames in the synchronous CPU stack.
                using end_row = std::pair<double, std::uint32_t>;
                std::priority_queue<std::uint32_t, std::vector<std::uint32_t>, std::greater<std::uint32_t>> free_rows;
                std::priority_queue<end_row, std::vector<end_row>, std::greater<end_row>>                   rows;
                std::uint32_t                                                                               row_count = 0;
                for (auto& event : current.events) {
                    while (!rows.empty() && rows.top().first <= event.start_ms) {
                        free_rows.push(rows.top().second);
                        rows.pop();
                    }
                    if (!free_rows.empty()) {
                        event.row = free_rows.top();
                        free_rows.pop();
                    } else
                        event.row = row_count++;
                    rows.emplace(event.end_ms, event.row);
                }
                current.rows = std::max(1u, row_count);
            }
            current.row_indices.resize(current.rows);
            for (std::size_t i = 0; i < current.events.size(); ++i) {
                const auto& event = current.events[i];
                auto&       row   = current.row_indices[event.row];
                row.events.push_back(i);
                row.prefix_end_ms.push_back(std::max(row.prefix_end_ms.empty() ? 0.0 : row.prefix_end_ms.back(), event.end_ms));
            }
            m_lanes.push_back(std::move(current));
        }
    }
    const auto priority = [&](const lane& value) {
        const auto& thread = m_capture->threads[value.thread];
        return std::tuple{!value.main, thread.id, value.kind};
    };
    std::sort(m_lanes.begin(), m_lanes.end(), [&](const lane& a, const lane& b) { return priority(a) < priority(b); });
}

auto perf_timeline::show_latest() -> void {
    if (auto capture = latest_perf_capture_snapshot(); capture && capture != m_capture)
        set_capture(std::move(capture));
    m_visible = true;
}
auto perf_timeline::fit() noexcept -> void {
    m_begin_ms = 0;
    m_span_ms  = m_total_ms;
}
auto perf_timeline::clamp_view() noexcept -> void {
    const double minimum = std::min(0.001, m_total_ms);
    m_span_ms            = std::clamp(m_span_ms, minimum, m_total_ms);
    m_begin_ms           = std::clamp(m_begin_ms, 0.0, std::max(0.0, m_total_ms - m_span_ms));
    m_scroll             = std::clamp(m_scroll, 0.0f, std::max(0.0f, m_content_height - m_plot.size.y));
}
auto perf_timeline::layout_lanes() -> void {
    m_layout.clear();
    m_content_height = 0;
    for (std::size_t i = 0; i < m_lanes.size(); ++i) {
        const auto& lane = m_lanes[i];
        if ((lane.kind == 0 && !m_show_cpu) || (lane.kind == 1 && !m_show_gpu) || (lane.kind == 2 && !m_show_queue))
            continue;
        const float height = k_lane_header + (lane.collapsed ? 0.0f : static_cast<float>(visible_rows(lane)) * k_row_height);
        m_layout.push_back({i, m_content_height, height});
        m_content_height += height + k_lane_gap;
    }
    clamp_view();
}

auto perf_timeline::visible_rows(const lane& value) const noexcept -> std::uint32_t {
    return value.kind == 0 && m_depth_limit ? std::min(value.rows, m_depth_limit) : value.rows;
}

auto perf_timeline::update(const input_state& input, glm::vec2 viewport) -> action {
    m_canvas.clear();
    if (!m_visible)
        return action::none;
    perf_zone_cpu zone("profiler:timeline_update");
    if (input.wz_key_pressed(GLFW_KEY_ESCAPE)) {
        hide();
        return action::none;
    }
    if (viewport != m_viewport.size) {
        m_dragging           = false;
        m_scrollbar_dragging = false;
    }
    m_viewport = {
        {0, 0},
        {std::max(0.0f, viewport.x), std::max(0.0f, viewport.y)}
    };
    if (viewport.x < 360 || viewport.y < 240) {
        m_hits.clear();
        m_lane_view.reset();
        m_canvas.fill(m_viewport, k_background, 300);
        m_canvas.text({
                          {8, 8},
                          {std::max(0.0f, viewport.x - 16), 40}
        },
                      "Profiler: enlarge the window. F8/Esc closes.",
                      16);
        return action::none;
    }
    const float left   = std::min(240.0f, std::max(110.0f, viewport.x * 0.25f));
    const float footer = viewport.y >= 360 ? 110.0f : 60.0f;
    m_plot             = {
        {left, 138},
        {std::max(1.0f, viewport.x - left - 16), std::max(1.0f, viewport.y - 138 - footer)}
    };
    m_scrollbar = {
        {viewport.x - 13, m_plot.position.y},
        {10,              m_plot.size.y    }
    };
    const bool recording = active_perf_capture_id() != 0;
    m_buttons            = {
        {{{12, 43}, {100, 27}}, "Record F6", false, !recording},
        {{{120, 43}, {90, 27}}, "Stop F7", false, recording},
        {{{218, 43}, {88, 27}}, "Fit Home"},
        {{{314, 43}, {65, 27}}, "CPU C", m_show_cpu},
        {{{387, 43}, {65, 27}}, "GPU G", m_show_gpu},
        {{{460, 43}, {83, 27}}, "Queue Q", m_show_queue},
        {{{std::max(555.0f, viewport.x - 105), 43}, {93, 27}}, "Close F8"},
        {{{12, 77}, {27, 27}}, "-", false, m_max_depth > 1 && (!m_depth_limit || m_depth_limit > 1)},
        {{{150, 77}, {27, 27}}, "+", false, m_depth_limit && m_depth_limit < m_max_depth},
        {{{185, 77}, {48, 27}}, "All", !m_depth_limit}
    };
    const auto mouse     = input.mouse_position();
    action     requested = action::none;
    if (input.wz_mouse_button_pressed(GLFW_MOUSE_BUTTON_LEFT)) {
        for (std::size_t i = 0; i < m_buttons.size(); ++i) {
            if (!m_buttons[i].enabled || !m_buttons[i].bounds.wz_contains(mouse))
                continue;
            if (i == 0)
                requested = action::start_capture;
            else if (i == 1)
                requested = action::stop_capture;
            else if (i == 2)
                fit();
            else if (i == 3)
                m_show_cpu = !m_show_cpu;
            else if (i == 4)
                m_show_gpu = !m_show_gpu;
            else if (i == 5)
                m_show_queue = !m_show_queue;
            else if (i == 6)
                hide();
            else if (i == 7)
                m_depth_limit = std::max(1u, std::min(m_depth_limit ? m_depth_limit : m_max_depth, m_max_depth) - 1);
            else if (i == 8) {
                if (++m_depth_limit >= m_max_depth)
                    m_depth_limit = 0;
            } else
                m_depth_limit = 0;
        }
    }
    if (!m_visible)
        return requested;
    if (input.wz_key_pressed(GLFW_KEY_HOME)) {
        fit();
        m_scroll = 0;
    }
    if (input.wz_key_pressed(GLFW_KEY_C))
        m_show_cpu = !m_show_cpu;
    if (input.wz_key_pressed(GLFW_KEY_G))
        m_show_gpu = !m_show_gpu;
    if (input.wz_key_pressed(GLFW_KEY_Q))
        m_show_queue = !m_show_queue;
    layout_lanes();
    if (input.wz_mouse_button_pressed(GLFW_MOUSE_BUTTON_LEFT) && mouse.y >= m_plot.position.y && mouse.y < m_plot.position.y + m_plot.size.y && mouse.x < m_plot.position.x) {
        const float y = mouse.y - m_plot.position.y + m_scroll;
        for (const auto& group : m_layout) {
            if (y >= group.y && y < group.y + group.height) {
                m_lanes[group.index].collapsed = !m_lanes[group.index].collapsed;
                ++m_layout_revision;
                break;
            }
        }
        layout_lanes();
    }
    const float wheel = input.scroll_delta().y;
    if (wheel != 0 && mouse.y >= m_plot.position.y && mouse.y < m_plot.position.y + m_plot.size.y) {
        if (input.wz_shift_down() || mouse.x < m_plot.position.x)
            m_scroll -= wheel * 65.0f;
        else if (m_plot.wz_contains(mouse)) {
            const double fraction  = std::clamp(static_cast<double>((mouse.x - m_plot.position.x) / m_plot.size.x), 0.0, 1.0);
            const double anchor    = m_begin_ms + fraction * m_span_ms;
            m_span_ms             *= std::pow(0.78, std::clamp(static_cast<double>(wheel), -12.0, 12.0));
            m_span_ms              = std::clamp(m_span_ms, std::min(0.001, m_total_ms), m_total_ms);
            m_begin_ms             = anchor - fraction * m_span_ms;
        }
    }
    if (input.wz_mouse_button_pressed(GLFW_MOUSE_BUTTON_LEFT) && m_scrollbar.wz_contains(mouse))
        m_scrollbar_dragging = true;
    if (m_scrollbar_dragging && input.wz_mouse_button_down(GLFW_MOUSE_BUTTON_LEFT)) {
        const float fraction = std::clamp((mouse.y - m_plot.position.y) / m_plot.size.y, 0.0f, 1.0f);
        m_scroll             = fraction * std::max(0.0f, m_content_height - m_plot.size.y);
    }
    if (!input.wz_mouse_button_down(GLFW_MOUSE_BUTTON_LEFT))
        m_scrollbar_dragging = false;
    if (input.wz_mouse_button_pressed(GLFW_MOUSE_BUTTON_LEFT) && m_plot.wz_contains(mouse)) {
        m_dragging       = true;
        m_moved          = false;
        m_press_position = mouse;
        m_press_begin    = m_begin_ms;
        m_press_scroll   = m_scroll;
    }
    bool select = false;
    if (m_dragging) {
        const glm::vec2 delta  = mouse - m_press_position;
        m_moved               |= std::abs(delta.x) + std::abs(delta.y) > 4;
        if (m_moved && input.wz_mouse_button_down(GLFW_MOUSE_BUTTON_LEFT)) {
            m_begin_ms = m_press_begin - static_cast<double>(delta.x / m_plot.size.x) * m_span_ms;
            m_scroll   = m_press_scroll - delta.y;
        }
        if (!input.wz_mouse_button_down(GLFW_MOUSE_BUTTON_LEFT)) {
            select     = !m_moved && input.wz_mouse_button_released(GLFW_MOUSE_BUTTON_LEFT) && m_plot.wz_contains(mouse);
            m_dragging = false;
        }
    }
    clamp_view();
    if (std::exchange(m_log_position_changed, false))
        locate_log();
    draw(input, select);
    draw_log_marker();
    return requested;
}

auto perf_timeline::set_log_position(std::optional<log_position> position) -> void {
    if (m_log_position && position && m_log_position->time == position->time && m_log_position->thread == position->thread)
        return;
    if (m_log_position || position)
        m_log_position_changed = true;
    m_log_position = position;
}

auto perf_timeline::locate_log() -> void {
    m_log_marker.reset();
    if (!m_capture || !m_log_position || m_log_position->time < m_capture->start || m_log_position->time > m_capture->end)
        return;
    const auto& position = *m_log_position;
    const double timestamp = time_ms(position.time - m_capture->start);
    for (std::size_t index = 0; index < m_lanes.size(); ++index) {
        auto& lane = m_lanes[index];
        const auto& thread = m_capture->threads[lane.thread];
        if (lane.kind != 0 || thread.id != position.thread)
            continue;
        std::optional<std::uint32_t> row;
        for (const auto& event : lane.events) {
            if (event.start_ms > timestamp)
                break;
            const auto& context = thread.events[event.event].context;
            if (event.end_ms >= timestamp && context.unit_id == position.context.unit_id && (!row || *row < event.row))
                row = event.row;
        }
        m_log_marker = log_marker{index, timestamp, row};
        m_show_cpu = true;
        lane.collapsed = false;
        if (row && m_depth_limit && *row >= m_depth_limit)
            m_depth_limit = 0;
        layout_lanes();
        const auto group = std::ranges::find(m_layout, index, &lane_layout::index);
        const float y = group->y + (row ? k_lane_header + *row * k_row_height : 0.0f);
        if (y < m_scroll || y + k_row_height > m_scroll + m_plot.size.y)
            m_scroll = y - m_plot.size.y * 0.3f;
        if (timestamp < m_begin_ms || timestamp >= m_begin_ms + m_span_ms)
            m_begin_ms = timestamp - m_span_ms * 0.5;
        clamp_view();
        return;
    }
}

auto perf_timeline::draw_log_marker() -> void {
    if (!m_log_marker || m_log_marker->time_ms < m_begin_ms || m_log_marker->time_ms > m_begin_ms + m_span_ms)
        return;
    const auto& marker = *m_log_marker;
    const auto group = std::ranges::find(m_layout, marker.lane, &lane_layout::index);
    if (group == m_layout.end())
        return;
    const auto& lane = m_lanes[marker.lane];
    const bool show_row = marker.row && !lane.collapsed && *marker.row < visible_rows(lane);
    const float y = m_plot.position.y + group->y - m_scroll + (show_row ? k_lane_header + *marker.row * k_row_height : 0.0f);
    const float x = m_plot.position.x + std::min(m_plot.size.x - 2, static_cast<float>((marker.time_ms - m_begin_ms) / m_span_ms) * m_plot.size.x);
    constexpr glm::vec4 accent{1.0f, 0.77f, 0.33f, 1.0f};
    m_canvas.fill(ui_rect{{x, m_plot.position.y}, {1, m_plot.size.y}}, {0.76f, 0.62f, 0.39f, 0.7f}, 475);
    m_canvas.fill(ui_rect{{x - 2, y}, {5, show_row ? k_row_height : k_lane_header}}.intersect(m_plot), accent, 476);
}

auto perf_timeline::event_bounds(const event_ref& event, float row_y) const noexcept -> ui_rect {
    const double pixels_per_ms = m_plot.size.x / m_span_ms;
    const float  first         = std::floor(static_cast<float>(std::clamp((event.start_ms - m_begin_ms) * pixels_per_ms, 0.0, static_cast<double>(m_plot.size.x))));
    const float  last          = std::max(first + 1.0f, std::ceil(static_cast<float>(std::clamp((event.end_ms - m_begin_ms) * pixels_per_ms, 0.0, static_cast<double>(m_plot.size.x)))));
    return ui_rect{
        {m_plot.position.x + first, row_y           },
        {last - first,              k_row_height - 2}
    }
        .intersect(m_plot);
}

auto perf_timeline::draw_lanes() -> void {
    perf_zone_cpu zone("profiler:timeline_lanes");
    ++m_lane_builds;
    m_lane_canvas.clear();
    m_hits.clear();
    m_coalesced = 0;
    m_visited   = 0;
    for (const auto& group : m_layout) {
        const auto& lane = m_lanes[group.index];
        const float y    = m_plot.position.y + group.y - m_scroll;
        if (y + group.height < m_plot.position.y || y > m_plot.position.y + m_plot.size.y)
            continue;
        const ui_rect group_clip = ui_rect{
            {0,                      y           },
            {m_viewport.size.x - 16, group.height}
        }
                                       .intersect({{0, m_plot.position.y}, {m_viewport.size.x - 16, m_plot.size.y}});
        m_lane_canvas.fill(group_clip, {0.055f, 0.07f, 0.10f, 1}, 320);
        const ui_rect header = ui_rect{
            {0,                      y                },
            {m_viewport.size.x - 16, k_lane_header - 1}
        }
                                   .intersect(group_clip);
        m_lane_canvas.fill(header, k_panel, 330);
        m_lane_canvas.text(ui_rect{
                               {8, std::max(y + 3, m_plot.position.y + 2)},
                               {m_plot.position.x - 16, 18}
        }
                               .intersect(group_clip),
                           std::string{lane.collapsed ? "+ " : "- "} + lane.name,
                           16,
                           {0.77f, 0.85f, 0.93f, 1});
        if (lane.collapsed)
            continue;
        const auto   rows         = visible_rows(lane);
        const double ms_per_pixel = m_span_ms / m_plot.size.x;
        const auto   first_row    = static_cast<std::uint32_t>(std::clamp(std::floor((m_plot.position.y - y - k_lane_header) / k_row_height), 0.0f, static_cast<float>(rows)));
        const auto   last_row     = static_cast<std::uint32_t>(std::clamp(std::ceil((m_plot.position.y + m_plot.size.y - y - k_lane_header) / k_row_height), 0.0f, static_cast<float>(rows)));
        for (std::uint32_t row = first_row; row < last_row; ++row) {
            const float row_y = y + k_lane_header + static_cast<float>(row) * k_row_height;
            if (row_y + k_row_height <= m_plot.position.y || row_y >= m_plot.position.y + m_plot.size.y)
                continue;
            const auto& index = lane.row_indices[row];
            auto        first = std::lower_bound(index.prefix_end_ms.begin(), index.prefix_end_ms.end(), m_begin_ms);
            std::size_t i     = static_cast<std::size_t>(first - index.prefix_end_ms.begin());
            while (i < index.events.size()) {
                const auto& reference = lane.events[index.events[i]];
                if (reference.start_ms > m_begin_ms + m_span_ms)
                    break;
                ++m_visited;
                const ui_rect bar = event_bounds(reference, row_y);
                if (bar.size.x > 0 && bar.size.y > 0) {
                    const auto& event = m_capture->threads[reference.thread].events[reference.event];
                    m_lane_canvas.fill(bar, event_color(event), 380);
                    m_hits.push_back({bar, reference});
                    if (bar.size.x > 50 && bar.size.y >= 13)
                        m_lane_canvas.text({
                                               bar.position + glm::vec2{3,              2             },
                                               {bar.size.x - 5, bar.size.y - 2}
                        },
                                           event.name ? event.name : "",
                                           16,
                                           {0.035f, 0.055f, 0.075f, 1});
                }
                ++i;
                // Skip a covered pixel with two binary searches, rather than visiting every
                // tiny scope in it. Prefix maxima preserve longer overlapping intervals.
                const double covered_until  = m_begin_ms + static_cast<double>(bar.position.x + bar.size.x - m_plot.position.x) * ms_per_pixel;
                const auto   ends           = std::upper_bound(index.prefix_end_ms.begin() + i, index.prefix_end_ms.end(), covered_until);
                const auto   starts         = std::lower_bound(index.events.begin() + i, index.events.end(), covered_until, [&](std::size_t event, double time) { return lane.events[event].start_ms < time; });
                const auto   next           = std::min(static_cast<std::size_t>(ends - index.prefix_end_ms.begin()),
                                                       static_cast<std::size_t>(starts - index.events.begin()));
                m_coalesced                += next - i;
                i                           = next;
            }
        }
    }
}

auto perf_timeline::draw(const input_state& input, bool select) -> void {
    m_canvas.fill(m_viewport, k_background, 300);
    m_canvas.fill({
                      {0,                 0  },
                      {m_viewport.size.x, 108}
    },
                  k_panel,
                  320);
    const auto title = m_capture ? fmt::format("PROFILER  /  CAPTURE {}   {:.3f} ms   {} events   {} dropped{}", m_capture->capture_id, m_total_ms, m_capture->event_count, m_capture->dropped_events, active_perf_capture_id() ? "  /  RECORDING NEW CAPTURE" : "")
                                 : std::string{"PROFILER  /  No stopped capture yet"};
    m_canvas.text({
                      {12, 12},
                      {std::max(0.0f, m_viewport.size.x - 24), 22}
    },
                  title,
                  16);
    for (std::size_t i = 0; i < m_buttons.size(); ++i) {
        const auto& button = m_buttons[i];
        const bool  active = i == 3 ? m_show_cpu : i == 4 ? m_show_gpu
                                               : i == 5   ? m_show_queue
                                                          : button.active;
        const bool  hover  = button.bounds.wz_contains(input.mouse_position()) && button.enabled;
        m_canvas.fill(button.bounds.intersect(m_viewport), !button.enabled ? glm::vec4{0.11f, 0.12f, 0.15f, 1} : active ? glm::vec4{0.14f, 0.38f, 0.39f, 1}
                                                                                                             : hover    ? glm::vec4{0.23f, 0.29f, 0.37f, 1}
                                                                                                                        : glm::vec4{0.13f, 0.17f, 0.23f, 1},
                      350);
        m_canvas.text({
                          button.bounds.position + glm::vec2{7,  5},
                          button.bounds.size - glm::vec2{12, 6}
        },
                      button.label,
                      16,
                      button.enabled ? glm::vec4{0.9f, 0.94f, 1, 1} : k_muted);
    }
    m_canvas.text({
                      {47,  82},
                      {100, 18}
    },
                  m_depth_limit ? fmt::format("Depth {}", m_depth_limit) : "Depth All",
                  16);
    m_canvas.text({
                      {245, 82},
                      {std::max(0.0f, m_viewport.size.x - 257), 18}
    },
                  "Marked CPU levels / display only",
                  16,
                  k_muted);
    m_canvas.text({
                      {12,                     113},
                      {m_plot.position.x - 18, 18 }
    },
                  "THREAD / CLICK TO COLLAPSE",
                  16,
                  k_muted);
    if (m_capture) {
        const double ideal     = m_span_ms / std::max(1.0, static_cast<double>(m_plot.size.x / 130.0f));
        const double magnitude = std::pow(10.0, std::floor(std::log10(std::max(ideal, 1e-9))));
        const double scale     = ideal / magnitude;
        const double step      = (scale <= 1 ? 1 : scale <= 2 ? 2
                                               : scale <= 5   ? 5
                                                              : 10) *
                                 magnitude;
        const double first     = std::ceil(m_begin_ms / step) * step;
        for (double time = first; time <= m_begin_ms + m_span_ms && time < first + step * 30; time += step) {
            const float x = m_plot.position.x + static_cast<float>((time - m_begin_ms) / m_span_ms) * m_plot.size.x;
            m_canvas.fill({
                              {x, m_plot.position.y},
                              {1, m_plot.size.y    }
            },
                          {0.12f, 0.16f, 0.21f, 1},
                          340);
            m_canvas.text({
                              {x + 3, 113},
                              {100,   18 }
            },
                          fmt::format("{:.3f} ms", time),
                          16,
                          k_muted);
        }
    }
    const view_key view{m_viewport.size, m_begin_ms, m_span_ms, m_scroll, m_layout_revision, m_depth_limit, m_show_cpu, m_show_gpu, m_show_queue};
    if (!m_lane_view || *m_lane_view != view) {
        draw_lanes();
        m_lane_view = view;
    }
    m_canvas.rectangles.insert(m_canvas.rectangles.end(), m_lane_canvas.rectangles.begin(), m_lane_canvas.rectangles.end());
    m_canvas.labels.insert(m_canvas.labels.end(), m_lane_canvas.labels.begin(), m_lane_canvas.labels.end());
    std::optional<event_ref> hover;
    for (const auto& hit : m_hits)
        if (hit.bounds.wz_contains(input.mouse_position()))
            hover = hit.event;
    if (select)
        m_selected = hover;
    // Keep a selected tiny event visible even when its pixel is represented by another event.
    for (const auto& group : m_layout) {
        const auto& lane = m_lanes[group.index];
        if (!m_selected || lane.collapsed || lane.thread != m_selected->thread ||
            m_selected->row >= visible_rows(lane) || m_selected->end_ms < m_begin_ms || m_selected->start_ms > m_begin_ms + m_span_ms)
            continue;
        const auto& event = m_capture->threads[m_selected->thread].events[m_selected->event];
        const int   kind  = event.kind == zone_kind::gpu ? 1 : event.kind == zone_kind::task_queue ? 2
                                                                                                   : 0;
        if (lane.kind != kind)
            continue;
        const auto b = event_bounds(*m_selected, m_plot.position.y + group.y - m_scroll + k_lane_header + m_selected->row * k_row_height);
        if (b.size.x <= 0 || b.size.y <= 0)
            continue;
        m_canvas.fill(b, event_color(event), 390);
        constexpr glm::vec4 color{0.94f, 0.98f, 1, 1};
        m_canvas.fill({
                          b.position,
                          {b.size.x, 1}
        },
                      color,
                      395);
        m_canvas.fill({
                          {b.position.x, b.position.y + b.size.y - 1},
                          {b.size.x,     1                          }
        },
                      color,
                      395);
        m_canvas.fill({
                          b.position,
                          {1, b.size.y}
        },
                      color,
                      395);
        m_canvas.fill({
                          {b.position.x + b.size.x - 1, b.position.y},
                          {1,                           b.size.y    }
        },
                      color,
                      395);
    }
    if (!m_capture || m_layout.empty()) {
        m_canvas.text({
                          m_plot.position + glm::vec2{24,                 25},
                          {m_plot.size.x - 40, 40}
        },
                      !m_capture ? "F6 records the game. F7 stops and opens the timeline." : m_lanes.empty() ? "This capture has no marked events."
                                                                                                             : "No lanes match the current filters.",
                      16);
    }
    m_canvas.fill(m_scrollbar, {0.08f, 0.10f, 0.14f, 1}, 350);
    const float ratio        = m_content_height > 0 ? std::min(1.0f, m_plot.size.y / m_content_height) : 1.0f;
    const float thumb_height = std::min(m_plot.size.y, std::max(18.0f, ratio * m_plot.size.y));
    const float scroll_range = std::max(0.0f, m_content_height - m_plot.size.y);
    const float thumb_y      = m_plot.position.y + (scroll_range > 0 ? m_scroll / scroll_range : 0) * (m_plot.size.y - thumb_height);
    m_canvas.fill({
                      {m_scrollbar.position.x, thumb_y     },
                      {m_scrollbar.size.x,     thumb_height}
    },
                  {0.31f, 0.40f, 0.51f, 1},
                  360);
    draw_details(hover);
}

auto perf_timeline::draw_details(const std::optional<event_ref>& hover) -> void {
    const float y            = m_plot.position.y + m_plot.size.y;
    const float width        = std::max(0.0f, m_viewport.size.x - 24);
    const bool  full_details = m_viewport.size.y - y >= 100;
    m_canvas.fill({
                      {0,                 y                    },
                      {m_viewport.size.x, m_viewport.size.y - y}
    },
                  k_panel,
                  400);
    const auto line = [&](float offset, std::string_view text, glm::vec4 color = glm::vec4{0.88f, 0.91f, 0.96f, 1}) {
        m_canvas.text({
                          {12,    y + offset},
                          {width, 18        }
        },
                      text,
                      16,
                      color);
    };
    const auto event = m_selected ? m_selected : hover;
    if (event && m_capture) {
        const auto& thread = m_capture->threads[event->thread];
        const auto& span   = thread.events[event->event];
        const auto& a      = span.attributes;
        const auto  suffix = fmt::format("{}{}", span.clipped_start || span.clipped_end ? "   [clipped]" : "", m_capture->dropped_events ? "   [partial data]" : "");
        if (span.kind == zone_kind::gpu)
            line(7, fmt::format("{}   {:.3f} ms GPU elapsed   [approximate alignment]{}", span.name ? span.name : "", event->end_ms - event->start_ms, suffix));
        else if (span.kind == zone_kind::task_queue)
            line(7, fmt::format("{}   {:.3f} ms queue delay{}", span.name ? span.name : "", event->end_ms - event->start_ms, suffix));
        else
            line(7, fmt::format("{}   {:.3f} ms inclusive   {:.3f} ms self{}", span.name ? span.name : "", event->end_ms - event->start_ms, event->self_ms, suffix));
        if (full_details) {
            if (span.kind == zone_kind::gpu)
                line(29, "Vulkan timestamp query. CPU/GPU alignment is estimated from readback time.", k_muted);
            else
                line(29, fmt::format("{}:{}:{}   {}", span.location.file_name(), span.location.line(), span.location.column(), span.location.function_name()), k_muted);
            auto details = fmt::format("{} #{}   unit {} / {}frame {} / tick {}", thread.name, thread.id, span.context.unit_id, span.context.kind == perf_execution_kind::async_task ? "origin " : "", span.context.frame_id, span.context.tick_id);
            if (a.task_id)
                details += fmt::format(" / task {}", a.task_id);
            if (a.lod >= 0)
                details += fmt::format("   LOD {}  chunk ({},{},{})  revision {}", a.lod, a.chunk_x, a.chunk_y, a.chunk_z, a.revision);
            line(49, details, k_muted);
            std::string path   = span.name ? span.name : "";
            auto        parent = span.parent_event;
            for (int depth = 0; parent && parent <= thread.events.size() && depth < 64; ++depth) {
                const auto& ancestor = thread.events[parent - 1];
                path                 = std::string{ancestor.name ? ancestor.name : ""} + " / " + path;
                parent               = ancestor.parent_event;
            }
            line(68, path, k_muted);
        }
    } else {
        line(8, "Click a scope for its source, duration, task, and chunk details.");
        if (full_details && m_capture && m_capture->dropped_events)
            line(32, "Capture buffer overflowed: partial self times may include missing children.", {0.95f, 0.65f, 0.30f, 1});
    }
    m_canvas.text({
                      {12,    m_viewport.size.y - 20},
                      {width, 18                    }
    },
                  fmt::format("Wheel zoom | Shift+wheel scroll | Drag pan | Click select | Home fit | F8/Esc close   {} pixel-merged", m_coalesced),
                  16,
                  k_muted);
}
