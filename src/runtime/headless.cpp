#include "runtime/headless.hpp"
#include "gameplay/game_state.hpp"
#include "log/log.hpp"
#include "log/log_sink.hpp"
#include "perf/capture.hpp"
#include "runtime/build_compatibility.hpp"
#include <fmt/format.h>

static_assert(terrain_system::k_chunk_size_in_cells == build_identity::chunk_cells);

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
    case launch_mode::load_game:
    case launch_mode::create_saved_game:
        notice(fmt::format("{} is not implemented yet ({}) - exiting.", configuration.mode == launch_mode::load_game ? "--load-game" : "--create-saved-game", configuration.mode == launch_mode::load_game ? options.load_game_path->string() : options.create_saved_game_path->string()));
        return 0;
    case launch_mode::multiplayer_join:
        notice(fmt::format("--multiplayer-join is not implemented yet ({}) - exiting.", *options.multiplayer_join_target));
        return 0;
    case launch_mode::headless_server:
        notice(fmt::format("--headless-server is not implemented yet (port {}, save {}) - exiting.", *options.headless_server_port, options.headless_server_save_path->string()));
        return 0;
    case launch_mode::build_id:
    case launch_mode::help:
        break;
    }
    throw std::logic_error("unhandled launch mode");
}
