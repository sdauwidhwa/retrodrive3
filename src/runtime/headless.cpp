#include "runtime/headless.hpp"
#include "core/thread_pool.hpp"
#include "gameplay/game_state.hpp"
#include "log/log.hpp"
#include "log/log_sink.hpp"
#include "network/owner_profile.hpp"
#include "network/session.hpp"
#include "perf/capture.hpp"
#include "runtime/build_compatibility.hpp"
#include "utils/defer.hpp"
#include <charconv>
#include <csignal>
#include <fmt/format.h>

static_assert(terrain_system::k_chunk_size_in_cells == build_identity::chunk_cells);

namespace {
volatile std::sig_atomic_t stop_requested{};
void                       request_stop(int) { stop_requested = 1; }
auto                       run_network_loop(const launch_options& options, const path_config& paths, bool host) -> int {
    stop_requested                                    = 0;
    const auto                           previous_int = std::signal(SIGINT, request_stop), previous_term = std::signal(SIGTERM, request_stop);
    defer                                restore_signals([&] {
        std::signal(SIGINT, previous_int);
        std::signal(SIGTERM, previous_term);
    });
    thread_pool                          workers;
    std::unique_ptr<net::server_session> server;
    std::unique_ptr<net::client_session> client;
    if (host) {
        server = net::server_session::load_world(*options.headless_server_save_path, 0xC0FFEE1234ULL);
        unsigned    port{};
        const auto& text = *options.headless_server_port;
        std::from_chars(text.data(), text.data() + text.size(), port);
        server->listen(static_cast<uint16_t>(port));
        server->save_world(*options.headless_server_save_path);
        fmt::print("Server listening on IPv4 TCP port {}, build {}. Ctrl+C stops and saves the world.\n", server->port(), build_identity::id);
        std::fflush(stdout);
    } else
        client = net::client_session::connect(*options.multiplayer_join_target, net::profile_for_server(paths.config.front(), *options.multiplayer_join_target));
    auto     previous = std::chrono::steady_clock::now(), last_save = previous;
    double   accumulated    = 0;
    uint64_t saved_revision = server ? server->state().terrain_world().edit_revision() : 0;
    bool     had_vessels    = server && !server->state().vessels().vessels.empty();
    bool     announced      = false;
    while (!stop_requested) {
        const auto now  = std::chrono::steady_clock::now();
        accumulated    += std::min(std::chrono::duration<double>(now - previous).count(), 0.25);
        previous        = now;
        if (server) {
            server->pump(workers);
            while (accumulated >= 1.0 / 60) {
                server->tick(1.0f / 60);
                accumulated -= 1.0 / 60;
            }
            const auto revision = server->state().terrain_world().edit_revision();
            if (now - last_save >= std::chrono::seconds{1}) {
                const bool has_vessels = !server->state().vessels().vessels.empty();
                if (revision != saved_revision || has_vessels || had_vessels)
                    server->save_world(*options.headless_server_save_path);
                had_vessels    = has_vessels;
                saved_revision = revision;
                last_save      = now;
            }
        } else {
            client->pump(workers);
            if (client->ready() && !announced) {
                fmt::print("Connected as server player {} (headless observer). Ctrl+C stops.\n", client->player());
                std::fflush(stdout);
                announced = true;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds{1});
    }
    if (server)
        server->save_world(*options.headless_server_save_path);
    return 0;
}
}

auto run_shared_launch(launch_configuration& configuration) -> std::optional<int> {
    if (configuration.mode == launch_mode::build_id) {
        fmt::print("{}\n", build_identity::id);
        return 0;
    }
    if (configuration.mode == launch_mode::help) {
        fmt::print("{}", launch_help());
        return 0;
    }
    configuration.paths.fill_default();
    std::error_code ignored;
    std::filesystem::create_directories(configuration.paths.logs.front(), ignored);
    set_log_directory(configuration.paths.logs.front());
    set_perf_dump_directory(configuration.paths.logs.front());
    log_info("RetroDrive starting up (logs/perf directory: {})", configuration.paths.logs.front().string());
    const auto  notice  = [](const std::string& message) { fmt::print("{}\n", message); log_info("{}", message); };
    const auto& options = configuration.options;
    switch (configuration.mode) {
    case launch_mode::menu:
        return std::nullopt;
    case launch_mode::headless_simulate: {
        game_state state(0xC0FFEE1234ULL);
        for (uint64_t tick = 0; tick < *options.headless_ticks; ++tick)
            gameplay_tick(state, 1.0f / 60.0f);
        fmt::print("Headless simulation: {} ticks, {}-cell chunks, build {}\n", state.tick_number(), build_identity::chunk_cells, build_identity::id);
        return 0;
    }
    case launch_mode::create_saved_game:
        net::server_session::create_world(*options.create_saved_game_path, 0xC0FFEE1234ULL);
        notice("Saved game created.");
        return 0;
    case launch_mode::load_game:
#if RETRODRIVE_CLIENT
        return std::nullopt;
#else
        net::server_session::load_world(*options.load_game_path);
        notice("Saved game loaded.");
        return 0;
#endif
    case launch_mode::multiplayer_join:
#if RETRODRIVE_CLIENT
        return std::nullopt;
#else
        return run_network_loop(options, configuration.paths, false);
#endif
    case launch_mode::headless_server:
        return run_network_loop(options, configuration.paths, true);
    case launch_mode::build_id:
    case launch_mode::help:
        break;
    }
    throw std::logic_error("unhandled launch mode");
}
