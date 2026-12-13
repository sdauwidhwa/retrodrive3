#include "perf/timeline.hpp"
#include "perf/zone_marker.hpp"
#include "ui/ui_theme.hpp"

#include <cmath>
#include <queue>
#include <tuple>

namespace {
constexpr float k_row_height  = 20.0f;
constexpr float k_lane_header = 23.0f;
constexpr float k_lane_gap    = 8.0f;
constexpr float k_axis_top    = 35.0f;
constexpr float k_plot_top    = 60.0f;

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
    m_log_position_changed   = true;
    m_dragging               = false;
    m_scroll_bar.wz_dragging = false;
    m_scroll_bar.offset      = 0;
    m_total_ms               = m_capture ? std::max(0.001, time_ms(m_capture->end - m_capture->start)) : 0.001;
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
    m_scroll_bar.clamp(m_content_height, m_plot.size.y);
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

auto perf_timeline::update(const timeline_input& input, glm::vec2 viewport) -> void {
    m_keys = input.keys;
    m_canvas.clear();
    if (!m_visible)
        return;
    perf_zone_cpu zone("profiler:timeline_update");
    if (input.wz_close) {
        hide();
        return;
    }
    if (viewport != m_viewport.size) {
        m_dragging               = false;
        m_scroll_bar.wz_dragging = false;
    }
    m_viewport = {
        {0, 0},
        {std::max(0.0f, viewport.x), std::max(0.0f, viewport.y)}
    };
    if (viewport.x < 360 || viewport.y < 240) {
        m_hits.clear();
        m_lane_view.reset();
        m_canvas.fill(m_viewport, ui_theme::k_background, 300);
        m_canvas.text({
                          {8, 8},
                          {std::max(0.0f, viewport.x - 16), 40}
        },
                      fmt::format("Enlarge the window. {}/{} closes.", m_keys.toggle, m_keys.close),
                      ui_theme::k_glyph_height);
        return;
    }
    const float left   = std::min(240.0f, std::max(110.0f, viewport.x * 0.25f));
    const float footer = viewport.y >= 360 ? 110.0f : 60.0f;
    m_plot             = {
        {left, k_plot_top},
        {std::max(1.0f, viewport.x - left - 16), std::max(1.0f, viewport.y - k_plot_top - footer)}
    };
    m_scroll_track = {
        {viewport.x - ui_theme::k_scroll_width - 3, m_plot.position.y},
        {ui_theme::k_scroll_width,                  m_plot.size.y    }
    };
    const auto mouse = input.mouse;
    if (input.wz_depth_less)
        m_depth_limit = std::max(1u, std::min(m_depth_limit ? m_depth_limit : m_max_depth, m_max_depth) - 1);
    if (input.wz_depth_more && m_depth_limit && ++m_depth_limit >= m_max_depth)
        m_depth_limit = 0;
    if (input.wz_depth_all)
        m_depth_limit = 0;
    if (input.wz_fit) {
        fit();
        m_scroll_bar.offset = 0;
    }
    if (input.wz_cpu)
        m_show_cpu = !m_show_cpu;
    if (input.wz_gpu)
        m_show_gpu = !m_show_gpu;
    if (input.wz_queue)
        m_show_queue = !m_show_queue;
    layout_lanes();
    if (input.wz_press && mouse.y >= m_plot.position.y && mouse.y < m_plot.position.y + m_plot.size.y && mouse.x < m_plot.position.x) {
        const float y = mouse.y - m_plot.position.y + m_scroll_bar.offset;
        for (const auto& group : m_layout) {
            if (y >= group.y && y < group.y + group.height) {
                m_lanes[group.index].collapsed = !m_lanes[group.index].collapsed;
                ++m_layout_revision;
                break;
            }
        }
        layout_lanes();
    }
    const float wheel = input.wheel;
    if (wheel != 0 && mouse.y >= m_plot.position.y && mouse.y < m_plot.position.y + m_plot.size.y) {
        if (input.wz_wheel_scrolls || mouse.x < m_plot.position.x)
            m_scroll_bar.offset -= wheel * 65.0f;
        else if (m_plot.wz_contains(mouse)) {
            const double fraction  = std::clamp(static_cast<double>((mouse.x - m_plot.position.x) / m_plot.size.x), 0.0, 1.0);
            const double anchor    = m_begin_ms + fraction * m_span_ms;
            m_span_ms             *= std::pow(0.78, std::clamp(static_cast<double>(wheel), -12.0, 12.0));
            m_span_ms              = std::clamp(m_span_ms, std::min(0.001, m_total_ms), m_total_ms);
            m_begin_ms             = anchor - fraction * m_span_ms;
        }
    }
    m_scroll_bar.update(mouse, input.wz_press, input.wz_down, m_scroll_track, m_content_height, m_plot.size.y);
    if (input.wz_press && m_plot.wz_contains(mouse)) {
        m_dragging       = true;
        m_moved          = false;
        m_press_position = mouse;
        m_press_begin    = m_begin_ms;
        m_press_scroll   = m_scroll_bar.offset;
    }
    bool select = false;
    if (m_dragging) {
        const glm::vec2 delta  = mouse - m_press_position;
        m_moved               |= std::abs(delta.x) + std::abs(delta.y) > 4;
        if (m_moved && input.wz_down) {
            m_begin_ms          = m_press_begin - static_cast<double>(delta.x / m_plot.size.x) * m_span_ms;
            m_scroll_bar.offset = m_press_scroll - delta.y;
        }
        if (!input.wz_down) {
            select     = !m_moved && input.wz_release && m_plot.wz_contains(mouse);
            m_dragging = false;
        }
    }
    clamp_view();
    if (std::exchange(m_log_position_changed, false))
        locate_log();
    draw(input, select);
    draw_log_marker();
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
    const auto&  position  = *m_log_position;
    const double timestamp = time_ms(position.time - m_capture->start);
    for (std::size_t index = 0; index < m_lanes.size(); ++index) {
        auto&       lane   = m_lanes[index];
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
        m_log_marker   = log_marker{index, timestamp, row};
        m_show_cpu     = true;
        lane.collapsed = false;
        if (row && m_depth_limit && *row >= m_depth_limit)
            m_depth_limit = 0;
        layout_lanes();
        const auto  group = std::ranges::find(m_layout, index, &lane_layout::index);
        const float y     = group->y + (row ? k_lane_header + *row * k_row_height : 0.0f);
        if (y < m_scroll_bar.offset || y + k_row_height > m_scroll_bar.offset + m_plot.size.y)
            m_scroll_bar.offset = y - m_plot.size.y * 0.3f;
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
    const auto  group  = std::ranges::find(m_layout, marker.lane, &lane_layout::index);
    if (group == m_layout.end())
        return;
    const auto&         lane     = m_lanes[marker.lane];
    const bool          show_row = marker.row && !lane.collapsed && *marker.row < visible_rows(lane);
    const float         y        = m_plot.position.y + group->y - m_scroll_bar.offset + (show_row ? k_lane_header + *marker.row * k_row_height : 0.0f);
    const float         x        = m_plot.position.x + std::min(m_plot.size.x - 2, static_cast<float>((marker.time_ms - m_begin_ms) / m_span_ms) * m_plot.size.x);
    constexpr glm::vec4 accent   = ui_theme::k_accent;
    m_canvas.fill(ui_rect{
                      {x, m_plot.position.y},
                      {1, m_plot.size.y    }
    },
                  {0.76f, 0.62f, 0.39f, 0.7f},
                  475);
    m_canvas.fill(ui_rect{
                      {x - 2, y                                      },
                      {5,     show_row ? k_row_height : k_lane_header}
    }
                      .intersect(m_plot),
                  accent,
                  476);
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
        const float y    = m_plot.position.y + group.y - m_scroll_bar.offset;
        if (y + group.height < m_plot.position.y || y > m_plot.position.y + m_plot.size.y)
            continue;
        const ui_rect group_clip = ui_rect{
            {0,                      y           },
            {m_viewport.size.x - 16, group.height}
        }
                                       .intersect({{0, m_plot.position.y}, {m_viewport.size.x - 16, m_plot.size.y}});
        m_lane_canvas.fill(group_clip, ui_theme::k_inset, 320);
        const ui_rect header = ui_rect{
            {0,                      y                },
            {m_viewport.size.x - 16, k_lane_header - 1}
        }
                                   .intersect(group_clip);
        m_lane_canvas.fill(header, ui_theme::k_panel, 330);
        m_lane_canvas.text(ui_rect{
                               {8, std::max(y + 3, m_plot.position.y + 2)},
                               {m_plot.position.x - 16, 18}
        }
                               .intersect(group_clip),
                           std::string{lane.collapsed ? "+ " : "- "} + lane.name,
                           ui_theme::k_glyph_height,
                           ui_theme::k_text);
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
                                           ui_theme::k_glyph_height,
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

auto perf_timeline::draw(const timeline_input& input, bool select) -> void {
    m_canvas.fill(m_viewport, ui_theme::k_background, 300);
    m_canvas.fill({
                      {0,                 0             },
                      {m_viewport.size.x, k_axis_top - 5}
    },
                  ui_theme::k_panel,
                  320);
    const auto title = m_capture ? fmt::format("Capture {}   {:.3f} ms   {} events   {} dropped{}", m_capture->capture_id, m_total_ms, m_capture->event_count, m_capture->dropped_events, active_perf_capture_id() ? "   /   recording a new capture" : "")
                                 : std::string{"No stopped capture yet"};
    m_canvas.text({
                      {12, 6},
                      {std::max(0.0f, m_viewport.size.x - 24), 22}
    },
                  title,
                  ui_theme::k_glyph_height);
    m_canvas.text({
                      {12,                     k_axis_top},
                      {m_plot.position.x - 18, 18        }
    },
                  "THREAD / CLICK TO COLLAPSE",
                  ui_theme::k_glyph_height,
                  ui_theme::k_text_muted);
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
                              {x + 3, k_axis_top},
                              {100,   18        }
            },
                          fmt::format("{:.3f} ms", time),
                          ui_theme::k_glyph_height,
                          ui_theme::k_text_muted);
        }
    }
    const view_key view{m_viewport.size, m_begin_ms, m_span_ms, m_scroll_bar.offset, m_layout_revision, m_depth_limit, m_show_cpu, m_show_gpu, m_show_queue};
    if (!m_lane_view || *m_lane_view != view) {
        draw_lanes();
        m_lane_view = view;
    }
    m_canvas.rectangles.insert(m_canvas.rectangles.end(), m_lane_canvas.rectangles.begin(), m_lane_canvas.rectangles.end());
    m_canvas.labels.insert(m_canvas.labels.end(), m_lane_canvas.labels.begin(), m_lane_canvas.labels.end());
    std::optional<event_ref> hover;
    for (const auto& hit : m_hits)
        if (hit.bounds.wz_contains(input.mouse))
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
        const auto b = event_bounds(*m_selected, m_plot.position.y + group.y - m_scroll_bar.offset + k_lane_header + m_selected->row * k_row_height);
        if (b.size.x <= 0 || b.size.y <= 0)
            continue;
        m_canvas.fill(b, event_color(event), 390);
        constexpr glm::vec4 color = ui_theme::k_text;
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
                      !m_capture ? fmt::format("{} records the game. {} stops and opens the timeline.", m_keys.record, m_keys.stop) : m_lanes.empty() ? "This capture has no marked events."
                                                                                                                                                      : "No lanes match the current filters.",
                      ui_theme::k_glyph_height);
    }
    m_scroll_bar.draw(m_canvas, m_scroll_track, m_content_height, m_plot.size.y, 350);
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
                  ui_theme::k_panel,
                  400);
    const auto line = [&](float offset, std::string_view text, glm::vec4 color = ui_theme::k_text) {
        m_canvas.text({
                          {12,    y + offset},
                          {width, 18        }
        },
                      text,
                      ui_theme::k_glyph_height,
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
                line(29, "Vulkan timestamp query. CPU/GPU alignment is estimated from readback time.", ui_theme::k_text_muted);
            else
                line(29, fmt::format("{}:{}:{}   {}", span.location.file_name(), span.location.line(), span.location.column(), span.location.function_name()), ui_theme::k_text_muted);
            auto details = fmt::format("{} #{}   unit {} / {}frame {} / tick {}", thread.name, thread.id, span.context.unit_id, span.context.kind == perf_execution_kind::async_task ? "origin " : "", span.context.frame_id, span.context.tick_id);
            if (a.task_id)
                details += fmt::format(" / task {}", a.task_id);
            if (a.lod >= 0)
                details += fmt::format("   LOD {}  chunk ({},{},{})  revision {}", a.lod, a.chunk_x, a.chunk_y, a.chunk_z, a.revision);
            line(49, details, ui_theme::k_text_muted);
            std::string path   = span.name ? span.name : "";
            auto        parent = span.parent_event;
            for (int depth = 0; parent && parent <= thread.events.size() && depth < 64; ++depth) {
                const auto& ancestor = thread.events[parent - 1];
                path                 = std::string{ancestor.name ? ancestor.name : ""} + " / " + path;
                parent               = ancestor.parent_event;
            }
            line(68, path, ui_theme::k_text_muted);
        }
    } else {
        line(8, "Click a scope for its source, duration, task, and chunk details.");
        if (full_details && m_capture && m_capture->dropped_events)
            line(32, "Capture buffer overflowed: partial self times may include missing children.", ui_theme::k_accent);
    }
    m_canvas.text({
                      {12,    m_viewport.size.y - 20},
                      {width, 18                    }
    },
                  fmt::format("Wheel zoom | {}+wheel scroll | Drag pan | Click select | {} fit | {}/{} close   {} pixel-merged", m_keys.pan, m_keys.fit, m_keys.toggle, m_keys.close, m_coalesced),
                  ui_theme::k_glyph_height,
                  ui_theme::k_text_muted);
}
