#pragma once

#include "core/thread_pool.hpp"
#include "runtime/launch.hpp"



class application {
public:
    static auto initialize(launch_configuration configuration) -> application&;
    static auto instance() -> application&;
    static auto wz_is_initialized() noexcept -> bool;
    static auto shutdown() noexcept -> void;

    application(const application&)                    = delete;
    application(application&&)                         = delete;
    auto operator=(const application&) -> application& = delete;
    auto operator=(application&&) -> application&      = delete;
    ~application()                                     = default;

    void run();

private:
    application() = default;


    path_config    paths;
    launch_options options;

    // General-purpose background worker pool (see thread_pool's own class comment) — an
    // application-wide resource rather than something owned per-game-session, since it has no
    // opinion on what kind of work it runs. terrain_render_manager submits high-priority visible
    // mesh work to this, while terrain_system::world_partition submits bounded, independently
    // generated chunks with coarse LODs first so a drawable fallback appears before refinement.
    // Those policies use the 0-15 range below; more consumers may follow.
    // Session-owned task groups close callbacks before their game/client state is destroyed;
    // the application-wide pool remains available when a session ends or disconnects.
    thread_pool background_thread_pool{0, 15};
};
