#pragma once

#include "gameplay/gameplay_world_rendering.hpp"
#include "graphics/graphics_settings.hpp"
#include "ui/dom_render.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>

namespace graphics {
class renderer;
class render_scene;
class rendered_window;
}
class thread_pool;

// Everything the render thread needs for one frame, answered by the main thread on request.
struct render_frame_packet {
    std::uint64_t                             perf_frame_id{};
    // Hands a new session's world rendering over; the render thread owns it from then on.
    std::unique_ptr<gameplay_world_rendering> p_opened_world;
    std::optional<gameplay_world_frame>       world;
    dom_render_batches                        ui;
    graphics::graphics_settings               graphics_settings;
};

// After initialization only this thread uses the renderer and the scene. It does all the waiting:
// for a free frame slot and swapchain image, then for the frame rate limit, then for the main
// thread's packet. It asks for each frame and wakes the main thread, which answers once and never
// waits for rendering. The limit busy-waits, since timed sleeps are too coarse on some platforms.
class render_thread {
public:
    render_thread(graphics::renderer& engine, graphics::render_scene& scene, graphics::rendered_window& window, const dom_render& ui_renderer, thread_pool& workers);
    ~render_thread();
    render_thread(const render_thread&)                    = delete;
    auto operator=(const render_thread&) -> render_thread& = delete;

    auto wz_frame_requested() const noexcept -> bool { return m_wz_frame_requested.load(std::memory_order_acquire); }
    // Answers the pending request.
    auto submit(render_frame_packet packet) -> void;
    // The last uploaded UI batches, to collect the next frame into without reallocating.
    auto take_spare_ui_batches() -> dom_render_batches;
    // Closes the session's world rendering and returns once it is gone, so game state can go.
    auto release_world() -> void;
    auto rethrow_if_failed() -> void;
    auto stop() noexcept -> void;

private:
    auto run() -> void;
    auto draw(render_frame_packet& packet) -> void;
    auto wait_for_frame_rate_limit() -> void;
    // Needs m_mutex, or the thread to have ended.
    auto release_world_now() -> void;

    graphics::renderer&                       m_engine;
    graphics::render_scene&                   m_scene;
    graphics::rendered_window&                m_window;
    const dom_render&                         m_ui_renderer;
    thread_pool&                              m_workers;
    std::unique_ptr<gameplay_world_rendering> m_p_world;
    graphics::graphics_settings               m_graphics_settings;
    std::chrono::steady_clock::time_point     m_next_frame_request_time;

    std::mutex                         m_mutex;
    std::condition_variable            m_condition;
    std::atomic<bool>                  m_wz_frame_requested{};
    std::optional<render_frame_packet> m_packet;
    dom_render_batches                 m_spare_ui;
    bool                               m_wz_release_requested{}, m_wz_stopping{}, m_wz_ended{};
    std::exception_ptr                 m_failure;
    std::thread                        m_thread;
};
