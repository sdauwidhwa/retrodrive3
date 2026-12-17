#include "render_thread.hpp"
#include "graphics/renderer.hpp"
#include "perf/capture.hpp"
#include "perf/zone_marker.hpp"

render_thread::render_thread(graphics::renderer& engine, graphics::render_scene& scene, graphics::rendered_window& window, const dom_render& ui_renderer, thread_pool& workers)
    : m_engine(engine)
    , m_scene(scene)
    , m_window(window)
    , m_ui_renderer(ui_renderer)
    , m_workers(workers) {
    m_thread = std::thread([this] { run(); });
}

render_thread::~render_thread() {
    stop();
}

auto render_thread::submit(render_frame_packet packet) -> void {
    {
        std::scoped_lock lock(m_mutex);
        m_packet             = std::move(packet);
        m_wz_frame_requested = false;
    }
    m_condition.notify_all();
}

auto render_thread::take_spare_ui_batches() -> dom_render_batches {
    std::scoped_lock lock(m_mutex);
    return std::exchange(m_spare_ui, {});
}

auto render_thread::release_world() -> void {
    std::unique_lock lock(m_mutex);
    if (!m_wz_ended) {
        m_wz_release_requested = true;
        m_condition.notify_all();
        m_condition.wait(lock, [&] { return !m_wz_release_requested || m_wz_ended; });
        if (!m_wz_release_requested)
            return;
    }
    m_wz_release_requested = false;
    lock.unlock();
    if (m_thread.joinable())
        m_thread.join();
    release_world_now();
}

auto render_thread::rethrow_if_failed() -> void {
    std::scoped_lock lock(m_mutex);
    if (m_failure)
        std::rethrow_exception(std::exchange(m_failure, {}));
}

auto render_thread::stop() noexcept -> void {
    {
        std::scoped_lock lock(m_mutex);
        m_wz_stopping = true;
    }
    m_condition.notify_all();
    if (m_thread.joinable())
        m_thread.join();
}

auto render_thread::release_world_now() -> void {
    // An unanswered packet may still hand over a world or point into the closing game state.
    if (m_packet) {
        if (m_packet->p_opened_world)
            close_gameplay_world_rendering(*m_packet->p_opened_world, m_engine, m_scene);
        m_packet->p_opened_world.reset();
        m_packet->world.reset();
    }
    if (m_p_world)
        close_gameplay_world_rendering(*m_p_world, m_engine, m_scene);
    m_p_world.reset();
}

auto render_thread::run() -> void {
    set_perf_thread_name("render");
    const auto handle_release = [&] {
        if (!m_wz_release_requested)
            return;
        release_world_now();
        m_wz_release_requested = false;
        m_condition.notify_all();
    };
    try {
        while (true) {
            {
                std::unique_lock lock(m_mutex);
                handle_release();
                if (m_wz_stopping)
                    break;
                const auto [width, height] = m_window.framebuffer_size();
                if (width == 0 || height == 0) {
                    m_condition.wait_for(lock, std::chrono::milliseconds{16}, [&] { return m_wz_stopping || m_wz_release_requested; });
                    continue;
                }
            }
            if (!m_engine.acquire_swapchain_image())
                continue;
            wait_for_frame_rate_limit();
            render_frame_packet packet;
            {
                std::unique_lock lock(m_mutex);
                m_wz_frame_requested = true;
                graphics::rendered_window::post_empty_event();
                while (true) {
                    m_condition.wait(lock, [&] { return m_packet || m_wz_stopping || m_wz_release_requested; });
                    if (!m_wz_release_requested)
                        break;
                    handle_release();
                }
                if (m_wz_stopping)
                    break;
                packet = std::move(*m_packet);
                m_packet.reset();
            }
            m_graphics_settings = packet.graphics_settings;
            m_window.set_vertical_sync_mode(m_graphics_settings.vertical_sync);
            draw(packet);
            std::scoped_lock lock(m_mutex);
            m_spare_ui = std::move(packet.ui);
        }
        m_engine.release_swapchain_image();
    } catch (...) {
        std::scoped_lock lock(m_mutex);
        m_failure = std::current_exception();
    }
    {
        std::scoped_lock lock(m_mutex);
        m_wz_ended           = true;
        m_wz_frame_requested = false;
    }
    m_condition.notify_all();
}

auto render_thread::wait_for_frame_rate_limit() -> void {
    if (!m_graphics_settings.wz_frame_rate_limited)
        return;
    using clock       = std::chrono::steady_clock;
    const auto period = std::chrono::duration_cast<clock::duration>(std::chrono::duration<double>(1 / static_cast<double>(m_graphics_settings.frame_rate_limit)));
    auto       now    = clock::now();
    if (now < m_next_frame_request_time) {
        perf_zone_cpu wait_zone("frame_rate_limit_wait", std::source_location::current(), {}, zone_kind::cpu_wait);
        while ((now = clock::now()) < m_next_frame_request_time)
            std::this_thread::yield();
    }
    // A frame late by less than a period keeps the schedule, so the average rate holds.
    m_next_frame_request_time = now - m_next_frame_request_time < period ? m_next_frame_request_time + period : now + period;
}

auto render_thread::draw(render_frame_packet& packet) -> void {
    perf_execution_scope frame_execution(perf_execution_kind::frame, packet.perf_frame_id);
    perf_zone_cpu        zone("render_frame");
    if (packet.p_opened_world) {
        if (m_p_world)
            close_gameplay_world_rendering(*m_p_world, m_engine, m_scene);
        m_p_world = std::move(packet.p_opened_world);
    }
    graphics::render_submit_desc submit{.p_scene = &m_scene};
    if (packet.world && m_p_world) {
        const auto& world = *packet.world;
        render_gameplay_world(*m_p_world, world, m_engine, m_scene, m_workers);
        submit = {
            .p_scene                = &m_scene,
            .lighting               = {.ambient_radiance            = {0.06f, 0.07f, 0.08f, 1.0f},
                                       .directional_light_direction = {-0.35f, -0.8f, -0.45f, 0.0f},
                                       .directional_light_radiance  = {1.15f, 1.08f, 0.96f, 0.0f}},
            .fog                    = {.color             = {0.015f, 0.02f, 0.04f, 1.0f},
                                       .density           = 1.0f / 100000.0f,
                                       .power             = 1.35f,
                                       .min_transmittance = 0.15f},
            .render_origin_world    = world.render_origin_world,
            .render_to_clip         = world.render_to_clip,
            .camera_render_position = world.camera_render_position,
            .camera_near_z          = world.camera_near_z,
            .camera_far_z           = world.camera_far_z,
        };
    }
    m_ui_renderer.submit(packet.ui, m_engine, m_scene);
    m_engine.render_submit(submit);
}
