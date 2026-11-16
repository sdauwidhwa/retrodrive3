#include "exception.hpp"
#include "runtime/headless.hpp"
#include "runtime/launch.hpp"
#include <fmt/format.h>

namespace {
auto parse(std::initializer_list<const char*> arguments) -> launch_configuration {
    return parse_launch_arguments(static_cast<int>(arguments.size()), arguments.begin());
}
auto require(bool value, const char* message) -> void {
    if (!value)
        throw std::runtime_error(message);
}
auto rejects(std::initializer_list<const char*> arguments, engine_error_code code) -> void {
    try {
        static_cast<void>(parse(arguments));
    } catch (const engine_exception& error) {
        require(error.code() == code, "wrong launch error");
        return;
    }
    throw std::runtime_error("invalid launch arguments were accepted");
}
}

auto run_launch_self_check() -> void {
    require(parse({"game"}).mode == launch_mode::menu, "default launch changed");
    const auto server = parse({"game", "--path-assets", "a", "--headless-server", "7777", "save with spaces", "--path-assets=b", "--path-shaders", "shaders", "--path-config", "config", "--path-saved-game", "slots", "--path-logs", "logs"});
    require(server.mode == launch_mode::headless_server && server.options.headless_server_port == "7777" && server.options.headless_server_save_path == "save with spaces", "shared server arguments lost values");
    require(server.paths.assets.size() == 2 && server.paths.assets[0] == "a" && server.paths.assets[1] == "b" && server.paths.shaders.front() == "shaders" && server.paths.config.front() == "config" && server.paths.saved_game.front() == "slots" && server.paths.logs.front() == "logs", "global paths differ by mode");
    require(parse({"game", "--headless-server=1234", "slot"}).options.headless_server_save_path == "slot", "two-value equals syntax failed");
    require(parse({"game", "--load-game=slot"}).mode == launch_mode::load_game, "load mode missing");
    require(parse({"game", "--create-saved-game", "slot"}).mode == launch_mode::create_saved_game, "create mode missing");
    require(parse({"game", "--multiplayer-join", "127.0.0.1:7777"}).mode == launch_mode::multiplayer_join, "join mode missing");
    require(parse({"game", "--headless-simulate=0"}).mode == launch_mode::headless_simulate, "zero-tick simulation became menu mode");
    require(parse({"game", "--headless-simulate", "3", "--path-logs", "logs"}).options.headless_ticks == 3, "simulation rejected global arguments");
    require(parse({"game", "--path-logs=--literal", "--help"}).paths.logs.front() == "--literal", "explicit equals value treated as an option");
    rejects({"game", "--headless-server", "7777"}, engine_error_code::application_option_value_missing);
    rejects({"game", "--headless-server", "7777", "--build-id"}, engine_error_code::application_option_value_missing);
    rejects({"game", "--path-logs", "--build-id"}, engine_error_code::application_option_value_missing);
    rejects({"game", "--path-assets="}, engine_error_code::application_option_value_missing);
    rejects({"game", "--build-id=yes"}, engine_error_code::application_option_value_unexpected);
    rejects({"game", "--headless-simulate", "-1"}, engine_error_code::application_option_value_invalid);
    rejects({"game", "--headless-simulate", "3x"}, engine_error_code::application_option_value_invalid);
    rejects({"game", "--headless-simulate", "18446744073709551616"}, engine_error_code::application_option_value_invalid);
    rejects({"game", "--load-game", "slot", "--headless-server", "7777", "slot"}, engine_error_code::application_launch_mode_conflict);
    rejects({"game", "--headless-simulate", "3", "--build-id"}, engine_error_code::application_launch_mode_conflict);
    rejects({"game", "--help", "--build-id"}, engine_error_code::application_launch_mode_conflict);
    rejects({"game", "--build-id", "--unknown"}, engine_error_code::unknown_application_option);
    auto utility = parse({"game", "--build-id", "--path-logs", "not-created-by-build-id"});
    require(run_shared_launch(utility) == 0 && utility.paths.assets.empty(), "utility launch initialized runtime paths");
    const auto help = launch_help();
    for (const auto flag : {"--help", "--build-id", "--path-assets", "--path-shaders", "--path-logs", "--path-config", "--path-saved-game", "--load-game", "--create-saved-game", "--multiplayer-join", "--headless-server", "--headless-simulate"})
        require(help.find(flag) != std::string_view::npos, "common help omitted an argument");
    fmt::print("PASS: shared launch modes, global paths, argument ordering/arity, conflicts, and utility dispatch\n");
}
