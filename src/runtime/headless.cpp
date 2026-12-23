#include "runtime/headless.hpp"
#include "core/thread_pool.hpp"
#include "log/log.hpp"
#include "network/client_auth.hpp"
#include "network/session.hpp"
#include "runtime/build_compatibility.hpp"
#include <csignal>
#include <fmt/format.h>
#include <fmt/ranges.h>
#include <fmt/std.h>
#include <thread>

namespace {
volatile std::sig_atomic_t g_wz_stop_requested{};
void                       request_stop(int) { g_wz_stop_requested = 1; }

class stop_on_signal {
public:
    stop_on_signal()
        : m_previous_int(std::signal(SIGINT, request_stop))
        , m_previous_term(std::signal(SIGTERM, request_stop)) { g_wz_stop_requested = 0; }
    ~stop_on_signal() {
        std::signal(SIGINT, m_previous_int);
        std::signal(SIGTERM, m_previous_term);
    }
    stop_on_signal(const stop_on_signal&)                    = delete;
    auto operator=(const stop_on_signal&) -> stop_on_signal& = delete;
    auto wz_requested() const -> bool { return g_wz_stop_requested; }

private:
    void (*m_previous_int)(int);
    void (*m_previous_term)(int);
};
}

auto run_headless_server(const launch_headless_server& command) -> int {
    const stop_on_signal                 stop;
    thread_pool                          workers;
    std::unique_ptr<net::server_session> server;
    try {
        server = net::server_session::load_world(command.directory, k_default_world_seed, command.wz_dev_wipe_incompatible_version_save, {}, new_game_load_order(command.data_patches));
        if (!command.data_patches.empty() && game_content().data_patches != new_game_load_order(command.data_patches))
            log_warn("The saved world in {} keeps its data patches {}; --data-patch applies only to a new world", command.directory, fmt::join(game_content().data_patches, ", "));
    } catch (const std::exception& error) {
        log_error("Server refused to start with save directory {}: {}", command.directory, error.what());
        throw;
    }
    server->listen(command.port);
    server->save_world(command.directory);
    fmt::print("Server listening on IPv4 TCP port {}, build {}. Ctrl+C stops and saves the world.\n", server->port(), build_identity::id);
    std::fflush(stdout);

    const double tick_seconds = server->state().engine.tick_seconds();
    auto         previous = std::chrono::steady_clock::now(), last_save = previous;
    double       accumulated    = 0;
    uint64_t     saved_revision = server->state().terrain_world().edit_revision();
    uint64_t     saved_factions = server->state().factions().revision;
    bool         had_vessels    = !server->state().vessels().vessels.empty();
    while (!stop.wz_requested()) {
        const auto now  = std::chrono::steady_clock::now();
        accumulated    += std::min(std::chrono::duration<double>(now - previous).count(), 0.25);
        previous        = now;
        server->pump(workers);
        while (accumulated >= tick_seconds) {
            server->tick(workers);
            accumulated -= tick_seconds;
        }
        if (now - last_save >= std::chrono::seconds{1}) {
            const auto revision    = server->state().terrain_world().edit_revision();
            const bool has_vessels = !server->state().vessels().vessels.empty();
            const auto factions    = server->state().factions().revision;
            if (revision != saved_revision || factions != saved_factions || has_vessels || had_vessels)
                server->save_world(command.directory);
            had_vessels    = has_vessels;
            saved_revision = revision;
            saved_factions = factions;
            last_save      = now;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds{1});
    }
    server->save_world(command.directory);
    return 0;
}

auto run_headless_observer(const launch_multiplayer_join& command, const path_config& paths) -> int {
    const stop_on_signal stop;
    thread_pool          workers;
    auto                 client    = net::client_session::connect(command.endpoint, net::load_or_create_client_key(paths.config.front()), command.player_profile, paths.cache.front());
    bool                 announced = false;
    while (!stop.wz_requested()) {
        client->pump(workers);
        if (client->ready() && !std::exchange(announced, true)) {
            fmt::print("Connected as server player {} (headless observer). Ctrl+C stops.\n", client->player());
            std::fflush(stdout);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds{1});
    }
    return 0;
}
