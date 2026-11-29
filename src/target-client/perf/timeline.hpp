#pragma once

#include "perf/capture.hpp"
#include "log/log_item.hpp"
#include "ui/canvas.hpp"

#include <optional>

class input_state;

// Native, modal inspector of an immutable stopped capture. Recording never exposes live worker
// storage to this class. It builds screen-space commands consumed by the existing UI renderer.
class perf_timeline {
public:
    enum class action { none,
                        start_capture,
                        stop_capture };

    auto set_capture(std::shared_ptr<const perf_capture_snapshot> capture) -> void;
    auto show_latest() -> void;
    auto hide() noexcept -> void {
        m_visible            = false;
        m_dragging           = false;
        m_scrollbar_dragging = false;
    }
    auto toggle() -> void {
        if (m_visible)
            hide();
        else
            show_latest();
    }
    auto wz_visible() const noexcept -> bool { return m_visible; }
    auto canvas() const noexcept -> const ui_canvas& { return m_canvas; }
    auto update(const input_state& input, glm::vec2 viewport) -> action;
    auto set_log_position(std::optional<log_position> position) -> void;
    auto wz_pointer_captured() const noexcept -> bool { return m_dragging || m_scrollbar_dragging; }

private:
    struct event_ref {
        std::size_t   thread{};
        std::size_t   event{};
        double        start_ms{};
        double        end_ms{};
        double        self_ms{};
        std::uint32_t row{};
    };
    struct lane {
        struct row_index {
            std::vector<std::size_t> events;
            std::vector<double>      prefix_end_ms;
        };
        std::size_t            thread{};
        int                    kind{}; // CPU (including waits), GPU, queue
        std::string            name;
        std::vector<event_ref> events;
        std::vector<row_index> row_indices;
        std::uint32_t          rows{1};
        bool                   main{};
        bool                   collapsed{};
    };
    struct lane_layout {
        std::size_t index;
        float       y;
        float       height;
    };
    struct hit_box {
        ui_rect   bounds;
        event_ref event;
    };
    struct button {
        ui_rect     bounds;
        std::string label;
        bool        active{};
        bool        enabled{true};
    };

    auto fit() noexcept -> void;
    auto clamp_view() noexcept -> void;
    auto layout_lanes() -> void;
    auto visible_rows(const lane& value) const noexcept -> std::uint32_t;
    auto event_bounds(const event_ref& event, float row_y) const noexcept -> ui_rect;
    auto draw_lanes() -> void;
    auto draw(const input_state& input, bool select) -> void;
    auto draw_details(const std::optional<event_ref>& hover) -> void;
    auto locate_log() -> void;
    auto draw_log_marker() -> void;

    std::shared_ptr<const perf_capture_snapshot> m_capture;
    std::vector<lane>                            m_lanes;
    std::vector<lane_layout>                     m_layout;
    std::vector<hit_box>                         m_hits;
    std::vector<button>                          m_buttons;
    std::optional<event_ref>                     m_selected;
    std::optional<log_position>                  m_log_position;
    struct log_marker {
        std::size_t lane{};
        double time_ms{};
        std::optional<std::uint32_t> row;
    };
    std::optional<log_marker>                    m_log_marker;
    bool                                         m_log_position_changed{};
    ui_canvas                                    m_canvas;
    ui_canvas                                    m_lane_canvas;
    struct view_key {
        glm::vec2     viewport{};
        double        begin{}, span{};
        float         scroll{};
        std::uint64_t revision{};
        std::uint32_t depth{};
        bool          cpu{}, gpu{}, queue{};
        auto          operator==(const view_key&) const -> bool = default;
    };
    std::optional<view_key> m_lane_view;
    std::uint64_t           m_layout_revision{};
    std::size_t             m_visited{};
    std::size_t             m_lane_builds{};
    ui_rect                 m_viewport;
    ui_rect                 m_plot;
    ui_rect                 m_scrollbar;
    double                  m_total_ms{0.001};
    double                  m_begin_ms{};
    double                  m_span_ms{0.001};
    float                   m_scroll{};
    float                   m_content_height{};
    std::uint32_t           m_depth_limit{}; // Zero displays every marked CPU level.
    std::uint32_t           m_max_depth{1};
    glm::vec2               m_press_position{};
    double                  m_press_begin{};
    float                   m_press_scroll{};
    bool                    m_visible{};
    bool                    m_show_cpu{true};
    bool                    m_show_gpu{true};
    bool                    m_show_queue{};
    bool                    m_dragging{};
    bool                    m_moved{};
    bool                    m_scrollbar_dragging{};
    std::size_t             m_coalesced{};
};
