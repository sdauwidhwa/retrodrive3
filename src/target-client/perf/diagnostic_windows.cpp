#include "perf/diagnostic_windows.hpp"
#include "ui/dom_layout.hpp"
#include "ui/dom_widgets.hpp"

#include <cmath>
#include <fmt/format.h>
#include <glm/common.hpp>

namespace {
constexpr float gap       = 8;
constexpr float log_layer = 640;

auto append_timeline(ui_canvas& output, const ui_canvas& timeline, ui_rect body) -> void {
    constexpr float offset = -130;
    const auto      place  = [body](ui_rect rect) {
        rect.position += body.position;
        return rect.intersect(body);
    };
    for (const auto& rect : timeline.rectangles)
        output.fill(place(rect.bounds), rect.color, rect.depth + offset);
    for (const auto& label : timeline.labels) {
        auto bounds = place(label.bounds);
        if (bounds.size.x > 0 && bounds.size.y > 0)
            output.labels.push_back({bounds, label.text, label.color, label.height, label.depth + offset, label.warn_fractional_glyphs});
    }
}

auto severity_color(log_level level) -> glm::vec4 {
    switch (level) {
    case log_level::error:
    case log_level::fatal_error:
        return ui_theme::k_error;
    case log_level::warning:
        return ui_theme::k_accent;
    default:
        return ui_theme::k_info;
    }
}
}

auto diagnostic_windows::cancel_drags() -> void {
    m_profiler.cancel_drag();
    m_log.cancel_drag();
    m_merged.cancel_drag();
}

auto diagnostic_windows::rebuild(perf_timeline& timeline) -> void {
    using input::act;
    m_interaction.reset(m_tree);
    cancel_drags();
    const auto root = dom_root(m_tree, static_cast<int>(input::scope_id::diagnostics), {.height_mode = dom_size_mode::fixed});
    const auto hide = [&timeline] { timeline.hide(); };
    if (m_joined || m_logs_closed) {
        floating_window::handlers events{.on_close = hide};
        if (m_joined)
            events.on_split = [this] {
                m_joined  = false;
                m_rebuild = true;
            };
        (m_joined ? m_merged : m_profiler).create(m_tree, root, m_joined ? U"Profiler and logs" : U"Profiler", 120, std::move(events));
    } else {
        const auto merge_on_drop = [this](floating_window& dragged, const floating_window& other, glm::vec2 point) {
            if (!other.title_bounds().wz_contains(point))
                return;
            const auto start        = glm::min(m_profiler.bounds.position, m_log.bounds.position);
            const auto end          = glm::max(m_profiler.bounds.position + m_profiler.bounds.size, m_log.bounds.position + m_log.bounds.size);
            m_merged.bounds         = {start, end - start};
            dragged.bounds.position = dragged.position_before_drag();
            m_joined                = true;
            m_rebuild               = true;
        };
        m_profiler.create(m_tree, root, U"Profiler", 120, {.on_close = hide, .on_drop = [this, merge_on_drop](glm::vec2 point) { merge_on_drop(m_profiler, m_log, point); }});
        m_log.create(m_tree, root, U"Logs", log_layer - 16, {.on_close = [this] {
                                                                 m_logs_closed = true;
                                                                 m_rebuild     = true; }, .on_drop = [this, merge_on_drop](glm::vec2 point) { merge_on_drop(m_log, m_profiler, point); }});
    }

    const auto          host = (m_joined ? m_merged : m_profiler).content();
    constexpr dom_style fit{.width_mode = dom_size_mode::fit, .flex_shrink = 0};
    const auto          button = [&](handle_dom_node row, int action = -1) { return dom_button(m_tree, row, {.action = action}, fit); };
    const auto          label  = [&](handle_dom_node row, dom_style style, std::u32string text = {}, glm::vec4 color = ui_theme::k_text) {
        style.padding_top = ui_theme::k_button_padding_y;
        return m_tree.create_text(std::move(text), {.color = color}, {}, m_tree.create_box(style, row));
    };
    m_toolbar.root       = dom_panel(m_tree, host, {.position = glm::vec2{}, .width_mode = dom_size_mode::fixed});
    const auto top       = dom_row(m_tree, m_toolbar.root);
    m_toolbar.record     = button(top, static_cast<int>(act::perf_record));
    m_toolbar.stop       = button(top, static_cast<int>(act::perf_stop));
    m_toolbar.fit        = button(top, static_cast<int>(act::diagnostics_fit));
    m_toolbar.cpu        = button(top, static_cast<int>(act::diagnostics_cpu));
    m_toolbar.gpu        = button(top, static_cast<int>(act::diagnostics_gpu));
    m_toolbar.queue      = button(top, static_cast<int>(act::diagnostics_queue));
    const auto depth     = dom_row(m_tree, m_toolbar.root);
    m_toolbar.depth_less = button(depth);
    m_toolbar.depth      = label(depth, {.width_mode = dom_size_mode::fixed, .width = 80, .flex_shrink = 0});
    m_toolbar.depth_more = button(depth);
    m_toolbar.depth_all  = button(depth);
    label(depth, {.flex_grow = 1}, U"Marked CPU levels / display only", ui_theme::k_text_muted);
    m_rebuild = false;
}

auto diagnostic_windows::update_toolbar(const perf_timeline& timeline, const input::controls& input) -> void {
    using input::act;
    const auto label     = [&](std::string_view name, act action) { return to_u32string(fmt::format("{} {}", name, input.keys_text(action))); };
    const bool recording = active_perf_capture_id() != 0;
    const auto filters   = timeline.filters();
    dom_button_set(m_tree, m_toolbar.record, {.label = label("Record", act::perf_record), .action = static_cast<int>(act::perf_record), .wz_enabled = !recording});
    dom_button_set(m_tree, m_toolbar.stop, {.label = label("Stop", act::perf_stop), .action = static_cast<int>(act::perf_stop), .wz_enabled = recording});
    dom_button_set(m_tree, m_toolbar.fit, {.label = label("Fit", act::diagnostics_fit), .action = static_cast<int>(act::diagnostics_fit)});
    dom_button_set(m_tree, m_toolbar.cpu, {.label = label("CPU", act::diagnostics_cpu), .action = static_cast<int>(act::diagnostics_cpu), .wz_selected = filters.wz_cpu});
    dom_button_set(m_tree, m_toolbar.gpu, {.label = label("GPU", act::diagnostics_gpu), .action = static_cast<int>(act::diagnostics_gpu), .wz_selected = filters.wz_gpu});
    dom_button_set(m_tree, m_toolbar.queue, {.label = label("Queue", act::diagnostics_queue), .action = static_cast<int>(act::diagnostics_queue), .wz_selected = filters.wz_queue});
    dom_button_set(m_tree, m_toolbar.depth_less, {.label = U"-", .on_click = [this] { m_depth_less = true; }, .wz_enabled = filters.max_depth > 1 && (!filters.depth_limit || filters.depth_limit > 1)});
    dom_button_set(m_tree, m_toolbar.depth_more, {.label = U"+", .on_click = [this] { m_depth_more = true; }, .wz_enabled = filters.depth_limit && filters.depth_limit < filters.max_depth});
    dom_button_set(m_tree, m_toolbar.depth_all, {.label = U"All", .on_click = [this] { m_depth_all = true; }, .wz_selected = !filters.depth_limit});
    if (auto* p_depth = m_tree.get(m_toolbar.depth))
        p_depth->text = to_u32string(filters.depth_limit ? fmt::format("Depth {}", filters.depth_limit) : "Depth All");
}

auto diagnostic_windows::wz_pointer_over(glm::vec2 point) const noexcept -> bool {
    if (m_joined)
        return m_merged.pixel_bounds().wz_contains(point);
    return m_profiler.pixel_bounds().wz_contains(point) || (!m_logs_closed && m_log.pixel_bounds().wz_contains(point));
}

auto diagnostic_windows::update(perf_timeline& timeline, input::controls& input, glm::vec2 viewport, const graphics::unifont_atlas& atlas) -> void {
    using input::act;
    m_canvas.clear();
    m_canvas.wz_replace_dom = false;
    m_consumed_input        = m_pointer_claimed || timeline.wz_pointer_captured() || m_log_scroll.wz_dragging;
    m_pointer_claimed       = m_consumed_input && input.active(act::ui_press);
    if (!timeline.wz_visible()) {
        m_interaction.reset(m_tree);
        cancel_drags();
        m_log_scroll.wz_dragging = false;
        if (std::exchange(m_logs_closed, false))
            m_rebuild = true;
        timeline.set_log_position({});
        return;
    }
    if (!m_tree.root().wz_valid()) {
        const auto  size   = glm::max(glm::vec2{0}, viewport - glm::vec2{gap * 3});
        const float height = std::min(size.y, std::max(390.0f, viewport.y * 0.46f));
        const float bottom = std::max(0.0f, viewport.y - height - gap);
        if (viewport.x >= 940) {
            const float split = size.x * 0.71f;
            m_profiler.bounds = {
                {gap,   bottom},
                {split, height}
            };
            m_log.bounds = {
                {split + 2 * gap, bottom},
                {size.x - split,  height}
            };
        } else {
            m_profiler.bounds = {
                {gap,           bottom},
                {size.x * 0.8f, height}
            };
            m_log.bounds = {
                {size.x * 0.55f + 2 * gap, gap           },
                {size.x * 0.45f,           size.y * 0.33f}
            };
        }
        m_profiler.minimum = {380, 370};
        m_merged.minimum   = {480, 520};
        m_rebuild          = true;
    }
    if (m_rebuild)
        rebuild(timeline);

    // Windows first, then the toolbar over the timeline's part of its window, then the DOM.
    const auto layout = [&] {
        m_tree.get(m_tree.root())->style.height = viewport.y;
        for (auto* p_window : {&m_merged, &m_profiler, &m_log})
            if ((p_window == &m_merged) == m_joined && !(p_window == &m_log && m_logs_closed))
                p_window->layout(m_tree, viewport);
        auto       timeline_body = m_profiler.content_bounds();
        auto       log_body      = m_log.content_bounds();
        const auto body          = m_merged.content_bounds();
        if (m_joined && body.size.x >= 900) {
            const float split = std::round(body.size.x * 0.71f);
            timeline_body     = {
                body.position,
                {split, body.size.y}
            };
            log_body = {
                body.position + glm::vec2{split + gap,               0          },
                {body.size.x - split - gap, body.size.y}
            };
        } else if (m_joined) {
            const float split = std::round(body.size.y * 0.68f);
            timeline_body     = {
                body.position,
                {body.size.x, split}
            };
            log_body = {
                body.position + glm::vec2{0,           split + gap              },
                {body.size.x, body.size.y - split - gap}
            };
        }
        m_tree.get(m_toolbar.root)->style.width = timeline_body.size.x;
        layout_tree(m_tree, m_tree.root(), viewport, atlas);
        const float toolbar       = std::min(m_tree.get(m_toolbar.root)->computed_size.y, timeline_body.size.y);
        timeline_body.position.y += toolbar;
        timeline_body.size.y     -= toolbar;
        return std::pair{timeline_body, log_body};
    };
    update_toolbar(timeline, input);
    layout();
    m_consumed_input  |= wz_pointer_over(input.mouse_position());
    m_pointer_claimed  = m_consumed_input && input.active(act::ui_press);
    m_interaction.update(m_tree, m_tree.root(), input);
    if (m_rebuild)
        rebuild(timeline);
    if (!input.active(act::ui_press))
        cancel_drags();
    update_toolbar(timeline, input);
    const auto [timeline_body, log_body] = layout();

    const auto  pointer      = input.mouse_position();
    const bool  moving_frame = m_profiler.wz_dragging() || m_log.wz_dragging() || m_merged.wz_dragging();
    const bool  wz_logs      = m_joined || !m_logs_closed;
    const bool  over_logs    = wz_logs && log_body.wz_contains(pointer) && !moving_frame && !timeline.wz_pointer_captured();
    const float wheel        = input.axis(act::ui_scroll).delta;
    timeline.set_log_position(wz_logs ? render_logs(log_body, pointer, wheel, over_logs && input.started(act::ui_press), input.active(act::ui_press), over_logs) : std::nullopt);

    if (!m_joined && !m_logs_closed && m_log.wz_close_fired(input)) {
        m_logs_closed = true;
        m_rebuild     = true;
    }
    timeline_input plot_input{
        .wz_wheel_scrolls = input.active(act::diagnostics_pan),
        .wz_close         = (m_joined ? m_merged : m_profiler).wz_close_fired(input),
        .wz_fit           = input.fired(act::diagnostics_fit),
        .wz_cpu           = input.fired(act::diagnostics_cpu),
        .wz_gpu           = input.fired(act::diagnostics_gpu),
        .wz_queue         = input.fired(act::diagnostics_queue),
        .wz_depth_less    = std::exchange(m_depth_less, false),
        .wz_depth_more    = std::exchange(m_depth_more, false),
        .wz_depth_all     = std::exchange(m_depth_all, false),
        .keys             = {input.keys_text(act::perf_record), input.keys_text(act::perf_stop), input.keys_text(act::perf_timeline), input.keys_text(act::window_close), input.keys_text(act::diagnostics_fit), input.keys_text(act::diagnostics_cpu), input.keys_text(act::diagnostics_gpu), input.keys_text(act::diagnostics_queue), input.keys_text(act::diagnostics_pan)},
    };
    const bool covered = !m_joined && !m_logs_closed && m_log.pixel_bounds().wz_contains(pointer);
    if ((!moving_frame && !covered && !m_log_scroll.wz_dragging && timeline_body.wz_contains(pointer)) || timeline.wz_pointer_captured()) {
        plot_input.mouse      = pointer - timeline_body.position;
        plot_input.wz_press   = input.started(act::ui_press);
        plot_input.wz_down    = input.active(act::ui_press);
        plot_input.wz_release = input.ended(act::ui_press);
        plot_input.wheel      = wheel;
    }
    timeline.update(plot_input, timeline_body.size);
    append_timeline(m_canvas, timeline.canvas(), timeline_body);
}

auto diagnostic_windows::render_logs(ui_rect bounds, glm::vec2 mouse, float wheel, bool wz_press, bool wz_down, bool pointer_over_logs) -> std::optional<log_position> {
    if (bounds.size.x <= 0 || bounds.size.y <= 0)
        return {};
    const auto anchor = m_rows_from_end && m_rows_from_end < m_items.size()
                            ? m_items[m_items.size() - 1 - m_rows_from_end].id
                            : 0;
    refresh_log_history(m_revision, m_items);
    if (anchor) {
        const auto after_anchor = std::ranges::upper_bound(m_items, anchor, {}, &log_item::id);
        m_rows_from_end         = static_cast<std::size_t>(m_items.end() - after_anchor);
    }
    m_canvas.fill(bounds, ui_theme::k_panel, log_layer);
    using namespace ui_theme;
    constexpr float line       = k_glyph_height;
    constexpr float heading    = line + 2 * k_button_padding_y + k_gap;
    constexpr float row_height = 2 * line + 2 * k_button_padding_y;
    const float     text_width = bounds.size.x - 2 * k_padding - k_scroll_width;
    m_canvas.text({
                      bounds.position + glm::vec2{k_padding,  k_button_padding_y},
                      {text_width, line              }
    },
                  "Hover to locate a log in the capture",
                  line,
                  k_text_muted,
                  log_layer + 2,
                  true);
    const auto capacity = static_cast<std::size_t>(std::max(0.0f, (bounds.size.y - heading) / row_height));
    if (m_items.empty() || capacity == 0)
        return {};

    // The bar counts rows from the oldest; the view stays anchored to the newest while at the end.
    const auto    content = static_cast<float>(m_items.size()), view = static_cast<float>(capacity);
    const ui_rect track{
        bounds.position + glm::vec2{bounds.size.x - k_scroll_width - 2, heading                },
        {k_scroll_width,                     bounds.size.y - heading}
    };
    m_log_scroll.offset = scroll_bar::range(content, view) - static_cast<float>(std::min(m_rows_from_end, m_items.size()));
    m_log_scroll.clamp(content, view);
    if (pointer_over_logs && wheel != 0)
        m_log_scroll.wheel(wheel > 0 ? 1.0f : -1.0f, 3, content, view);
    m_log_scroll.update(mouse, wz_press, wz_down, track, content, view);
    m_log_scroll.offset = std::round(m_log_scroll.offset);
    m_rows_from_end     = static_cast<std::size_t>(scroll_bar::range(content, view) - m_log_scroll.offset);
    m_log_scroll.draw(m_canvas, track, content, view, log_layer + 1);
    const auto                  end   = m_items.size() - m_rows_from_end;
    const auto                  start = end > capacity ? end - capacity : 0;
    std::optional<log_position> hovered;
    for (std::size_t i = start; i < end; ++i) {
        const auto&   item     = m_items[i];
        const auto&   position = item.position;
        const ui_rect row{
            bounds.position + glm::vec2{0,                                  heading + row_height * static_cast<float>(i - start)},
            {bounds.size.x - k_scroll_width - 4, row_height - 1                                      }
        };
        if (pointer_over_logs && row.wz_contains(mouse)) {
            hovered = position;
            m_canvas.fill(row, k_hover, log_layer + 1);
        }
        const auto      stamp   = std::chrono::duration<double>(position.time - m_items.front().position.time).count();
        const auto      context = position.context.kind == perf_execution_kind::async_task ? fmt::format(" · task {}", position.context.unit_id) : std::string{};
        const auto      header  = fmt::format("{:.3f}s  T{}{}  {} · {}", stamp, position.thread, context, log_level_name(item.level), log_domain_name(item.domain));
        const glm::vec2 inset{k_padding, k_button_padding_y};
        m_canvas.text({
                          row.position + inset,
                          {text_width, line}
        },
                      header,
                      line,
                      severity_color(item.level),
                      log_layer + 2,
                      true);
        m_canvas.text({
                          row.position + inset + glm::vec2{0,          line},
                          {text_width, line}
        },
                      item.message,
                      line,
                      k_text,
                      log_layer + 2,
                      true);
    }
    return hovered;
}
