#include "perf/diagnostic_windows.hpp"
#include "ui/dom_layout.hpp"

#include <cmath>
#include <fmt/format.h>
#include <glm/common.hpp>

namespace {
constexpr float gap              = 8;
constexpr float log_layer        = 640;
constexpr float log_glyph_height = static_cast<float>(graphics::unifont_atlas::k_cell_size);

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
        return {1.0f, 0.49f, 0.44f, 1.0f};
    case log_level::warning:
        return {1.0f, 0.77f, 0.33f, 1.0f};
    default:
        return {0.63f, 0.78f, 0.89f, 1.0f};
    }
}
}

auto diagnostic_windows::rebuild() -> void {
    m_interaction.reset(m_tree);
    m_tree.clear();
    m_profiler.cancel_drag();
    m_log.cancel_drag();
    m_merged.cancel_drag();
    m_tree.set_root(m_tree.create_box({.height_mode = dom_size_mode::fixed}));
    const auto root = m_tree.root();
    if (m_joined) {
        m_merged.create(m_tree, root, U"Profiler and logs", 120, {}, [this] {
            m_joined  = false;
            m_rebuild = true;
        });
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
        m_profiler.create(m_tree, root, U"Profiler", 120, [this, merge_on_drop](glm::vec2 point) { merge_on_drop(m_profiler, m_log, point); });
        m_log.create(m_tree, root, U"Logs", log_layer - 16, [this, merge_on_drop](glm::vec2 point) { merge_on_drop(m_log, m_profiler, point); });
    }
    m_rebuild = false;
}

auto diagnostic_windows::layout(glm::vec2 viewport, const graphics::unifont_atlas& atlas) -> void {
    m_tree.get(m_tree.root())->style.height = viewport.y;
    if (m_joined) {
        m_merged.layout(m_tree, viewport);
    } else {
        m_profiler.layout(m_tree, viewport);
        m_log.layout(m_tree, viewport);
    }
    layout_tree(m_tree, m_tree.root(), viewport, atlas);
}

auto diagnostic_windows::wz_pointer_over(glm::vec2 point) const noexcept -> bool {
    return m_joined ? m_merged.pixel_bounds().wz_contains(point)
                    : m_profiler.pixel_bounds().wz_contains(point) || m_log.pixel_bounds().wz_contains(point);
}

auto diagnostic_windows::update(perf_timeline& timeline, const input_state& input, glm::vec2 viewport, const graphics::unifont_atlas& atlas, const ui_action_map& actions) -> perf_timeline::action {
    m_canvas.clear();
    m_canvas.wz_replace_dom = false;
    m_consumed_input        = m_pointer_claimed || timeline.wz_pointer_captured();
    m_pointer_claimed       = m_consumed_input && input.wz_any_mouse_button_down();
    if (!timeline.wz_visible()) {
        m_interaction.reset(m_tree);
        m_profiler.cancel_drag();
        m_log.cancel_drag();
        m_merged.cancel_drag();
        timeline.set_log_position({});
        return perf_timeline::action::none;
    }
    if (!m_tree.root().wz_valid()) {
        const auto  size   = glm::max(glm::vec2{0}, viewport - glm::vec2{gap * 3});
        const float height = std::min(size.y, std::max(310.0f, viewport.y * 0.46f));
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
        m_profiler.minimum = {380, 290};
        m_merged.minimum   = {480, 410};
        rebuild();
    }
    layout(viewport, atlas);
    m_consumed_input       |= wz_pointer_over(input.mouse_position());
    m_pointer_claimed       = m_consumed_input && input.wz_any_mouse_button_down();
    input_state pane_input  = input;
    if (!m_consumed_input)
        pane_input.clear_keyboard();
    m_interaction.update(m_tree, m_tree.root(), pane_input, actions);
    if (m_rebuild)
        rebuild();
    if (!input.wz_mouse_button_down(GLFW_MOUSE_BUTTON_LEFT)) {
        m_profiler.cancel_drag();
        m_log.cancel_drag();
        m_merged.cancel_drag();
    }
    layout(viewport, atlas);

    auto timeline_body = m_profiler.content_bounds();
    auto log_body      = m_log.content_bounds();
    if (m_joined) {
        const auto body = m_merged.content_bounds();
        if (body.size.x >= 900) {
            const float split = std::round(body.size.x * 0.71f);
            timeline_body     = {
                body.position,
                {split, body.size.y}
            };
            log_body = {
                body.position + glm::vec2{split + gap,               0          },
                {body.size.x - split - gap, body.size.y}
            };
        } else {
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
    }
    const auto pointer      = input.mouse_position();
    const bool moving_frame = m_profiler.wz_dragging() || m_log.wz_dragging() || m_merged.wz_dragging();
    const bool over_logs    = log_body.wz_contains(pointer) && !moving_frame && !timeline.wz_pointer_captured();
    timeline.set_log_position(render_logs(log_body, input, over_logs));

    input_state plot_input = pane_input;
    const bool  covered    = !m_joined && m_log.pixel_bounds().wz_contains(pointer);
    if ((!moving_frame && !covered && timeline_body.wz_contains(pointer)) || timeline.wz_pointer_captured())
        plot_input.set_mouse_position(pointer - timeline_body.position);
    else
        plot_input.clear_pointer();
    const auto action = timeline.update(plot_input, timeline_body.size);
    append_timeline(m_canvas, timeline.canvas(), timeline_body);
    return action;
}

auto diagnostic_windows::render_logs(ui_rect bounds, const input_state& input, bool pointer_over_logs) -> std::optional<log_position> {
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
    m_canvas.fill(bounds, {0.08f, 0.10f, 0.14f, 1}, log_layer);
    constexpr float heading    = 25;
    constexpr float row_height = 39;
    m_canvas.text({
                      bounds.position + glm::vec2{8,                  4 },
                      {bounds.size.x - 16, 18}
    },
                  "Hover to locate a log in the capture",
                  log_glyph_height,
                  {0.73f, 0.79f, 0.86f, 1},
                  log_layer + 2,
                  true);
    const auto capacity = static_cast<std::size_t>(std::max(0.0f, (bounds.size.y - heading) / row_height));
    if (m_items.empty() || capacity == 0)
        return {};

    const auto scroll_limit           = static_cast<std::ptrdiff_t>(m_items.size() > capacity ? m_items.size() - capacity : 0);
    const auto wheel                  = input.scroll_delta().y;
    const auto delta                  = pointer_over_logs && wheel != 0 ? (wheel > 0 ? 3 : -3) : 0;
    m_rows_from_end                   = static_cast<std::size_t>(std::clamp(static_cast<std::ptrdiff_t>(m_rows_from_end) + delta, std::ptrdiff_t{0}, scroll_limit));
    const auto                  end   = m_items.size() - m_rows_from_end;
    const auto                  start = end > capacity ? end - capacity : 0;
    std::optional<log_position> hovered;
    for (std::size_t i = start; i < end; ++i) {
        const auto&   item     = m_items[i];
        const auto&   position = item.position;
        const ui_rect row{
            bounds.position + glm::vec2{0,             heading + row_height * static_cast<float>(i - start)},
            {bounds.size.x, row_height - 1                                      }
        };
        if (pointer_over_logs && row.wz_contains(input.mouse_position())) {
            hovered = position;
            m_canvas.fill(row, {0.22f, 0.27f, 0.34f, 1}, log_layer + 1);
        }
        const auto stamp   = std::chrono::duration<double>(position.time - m_items.front().position.time).count();
        const auto context = position.context.kind == perf_execution_kind::async_task ? fmt::format(" · task {}", position.context.unit_id) : std::string{};
        const auto header  = fmt::format("{:.3f}s  T{}{}  {} · {}", stamp, position.thread, context, log_level_name(item.level), log_domain_name(item.domain));
        m_canvas.text({
                          row.position + glm::vec2{8,               1 },
                          {row.size.x - 16, 16}
        },
                      header,
                      log_glyph_height,
                      severity_color(item.level),
                      log_layer + 2,
                      true);
        m_canvas.text({
                          row.position + glm::vec2{8,               18},
                          {row.size.x - 16, 18}
        },
                      item.message,
                      log_glyph_height,
                      {0.88f, 0.91f, 0.96f, 1},
                      log_layer + 2,
                      true);
    }
    return hovered;
}
