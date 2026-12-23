#include "runtime/launch.hpp"
#include "exception.hpp"
#include "gameplay/data_patch.hpp"
#include "gameplay/player_identity.hpp"
#include "network/tcp.hpp"
#include "utils/platform_specific.hpp"
#include <array>
#include <charconv>
#include <cstdlib>
#include <fmt/format.h>
#include <ranges>

namespace {
auto invalid(std::string detail) -> engine_exception {
    return engine_exception(engine_error_code::application_option_value_invalid, std::move(detail));
}

auto environment_paths(const char* name) -> std::vector<std::filesystem::path> {
    std::vector<std::filesystem::path> result;
    // The Windows CRT deprecates the standard std::getenv in favour of its own _dupenv_s.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    const char* value = std::getenv(name);
#pragma clang diagnostic pop
    if (!value)
        return result;
    for (std::string_view rest = value; !rest.empty();) {
        const auto end = std::min(rest.find_first_of(k_path_list_separators), rest.size());
        if (end)
            result.emplace_back(rest.substr(0, end));
        rest.remove_prefix(std::min(end + 1, rest.size()));
    }
    return result;
}

auto environment_paths(const char* name, std::filesystem::path fallback) -> std::vector<std::filesystem::path> {
    auto result = environment_paths(name);
    if (result.empty())
        result.push_back(std::move(fallback));
    return result;
}

struct subcommand_spec {
    std::string_view name;
    size_t           value_count{};
    auto             (*make)(std::span<const std::string_view> values) -> launch_command;
};
constexpr std::array k_subcommands{
    subcommand_spec{"help",              0, [](std::span<const std::string_view>) -> launch_command { return launch_help{}; }                                          },
    subcommand_spec{"build-id",          0, [](std::span<const std::string_view>) -> launch_command { return launch_build_id{}; }                                      },
    subcommand_spec{"create-saved-game", 1, [](std::span<const std::string_view> values) -> launch_command { return launch_create_saved_game{.directory = values[0]}; }},
    subcommand_spec{"load-game",         1, [](std::span<const std::string_view> values) -> launch_command { return launch_load_game{.directory = values[0]}; }        },
    subcommand_spec{"multiplayer-join",  1, [](std::span<const std::string_view> values) -> launch_command {
                        if (const auto problem = net::endpoint_problem(values[0]); !problem.empty())
                            throw invalid(fmt::format("multiplayer-join: {}", problem));
                        return launch_multiplayer_join{.endpoint = std::string{values[0]}};
                    }                                                                                                       },
    subcommand_spec{"headless-server",   2, [](std::span<const std::string_view> values) -> launch_command {
                        uint16_t   port{};
                        const auto parsed = std::from_chars(values[0].data(), values[0].data() + values[0].size(), port);
                        if (parsed.ec != std::errc{} || parsed.ptr != values[0].data() + values[0].size() || !port)
                            throw invalid("headless-server: expected a TCP port of 1 to 65535");
                        return launch_headless_server{.port = port, .directory = values[1]};
                    }                                                                                                       },
    subcommand_spec{"headless-simulate", 1, [](std::span<const std::string_view> values) -> launch_command {
                        uint64_t   ticks{};
                        const auto parsed = std::from_chars(values[0].data(), values[0].data() + values[0].size(), ticks);
                        if (parsed.ec != std::errc{} || parsed.ptr != values[0].data() + values[0].size())
                            throw invalid("headless-simulate: expected an unsigned tick count");
                        return launch_headless_simulate{.ticks = ticks};
                    }                                                                                                       },
};

// apply returns false when the subcommand does not take the option.
struct option_spec {
    std::string_view name;
    bool             takes_value{};
    std::string_view accepted_by; // The subcommands taking it, for the error; empty for every one.
    auto             (*apply)(launch_configuration&, std::string_view value) -> bool;
};
constexpr std::array k_options{
    option_spec{"--perf-capture",                       false, "",                                     [](launch_configuration& app, std::string_view) {
                    app.wz_perf_capture = true;
                    return true;
                }},
    option_spec{"--data-patch",                         true,  "create-saved-game or headless-server", [](launch_configuration& app, std::string_view value) {
                    if (!valid_data_patch_id(value))
                        throw invalid("--data-patch: expected a data patch ID of a-z, 0-9 and _");
                    return std::visit([&](auto& command) {
                        if constexpr (requires { command.data_patches; }) {
                            command.data_patches.emplace_back(value);
                            return true;
                        } else
                            return false;
                    },
                                      app.command);
                }},
    option_spec{"--dev-wipe-incompatible-version-save", false, "headless-server",                      [](launch_configuration& app, std::string_view) {
                    auto* command = std::get_if<launch_headless_server>(&app.command);
                    if (!command)
                        return false;
                    command->wz_dev_wipe_incompatible_version_save = true;
                    return true;
                }},
    option_spec{"--player-profile",                     true,  "multiplayer-join",                     [](launch_configuration& app, std::string_view value) {
                    auto* command = std::get_if<launch_multiplayer_join>(&app.command);
                    if (!command)
                        return false;
                    if (!valid_player_profile(value))
                        throw invalid("--player-profile: expected 1 to 32 bytes of UTF-8 without control characters");
                    command->player_profile = value;
                    return true;
                }},
};
}

auto parse_launch_arguments(int argc, const char* const* argv) -> launch_configuration {
    const auto           working_directory = std::filesystem::current_path();
    launch_configuration configuration{
        .paths = {
                  .assets     = environment_paths("RETRODRIVE_PATH_ASSETS", executable_directory() / "assets"),
                  .data       = environment_paths("RETRODRIVE_PATH_DATA", executable_directory() / "data"),
                  .shaders    = environment_paths("RETRODRIVE_PATH_SHADERS", executable_directory() / "shaders"),
                  .logs       = environment_paths("RETRODRIVE_PATH_LOGS", working_directory / "logs"),
                  .config     = environment_paths("RETRODRIVE_PATH_CONFIG", working_directory / "config"),
                  .saved_game = environment_paths("RETRODRIVE_PATH_SAVED_GAME", working_directory / "saved_game"),
                  .cache      = environment_paths("RETRODRIVE_PATH_CACHE", working_directory / "cache"),
                  }
    };

    int next = 1;
    if (next < argc && !std::string_view{argv[next]}.starts_with("--")) {
        const std::string_view name    = argv[next++];
        const auto             command = std::ranges::find(k_subcommands, name, &subcommand_spec::name);
        if (command == k_subcommands.end())
            throw engine_exception(engine_error_code::unknown_application_subcommand, fmt::format("{}; run help for the subcommands", name));
        std::array<std::string_view, 2> values;
        for (size_t i = 0; i < command->value_count; ++i, ++next) {
            if (next >= argc || std::string_view{argv[next]}.empty() || std::string_view{argv[next]}.starts_with("--"))
                throw engine_exception(engine_error_code::application_option_value_missing, std::string{name});
            values[i] = argv[next];
        }
        configuration.command = command->make(std::span{values}.first(command->value_count));
    }

    for (; next < argc; ++next) {
        const std::string_view argument  = argv[next];
        const auto             separator = argument.find('=');
        const auto             name      = argument.substr(0, separator);
        const auto             option    = std::ranges::find(k_options, name, &option_spec::name);
        if (option == k_options.end())
            throw engine_exception(engine_error_code::unknown_application_option, fmt::format("{}; run help for the options", argument));
        std::string_view value;
        if (option->takes_value) {
            if (separator != std::string_view::npos)
                value = argument.substr(separator + 1);
            else if (next + 1 < argc && !std::string_view{argv[next + 1]}.starts_with("--"))
                value = argv[++next];
            if (value.empty())
                throw engine_exception(engine_error_code::application_option_value_missing, std::string{name});
        } else if (separator != std::string_view::npos)
            throw engine_exception(engine_error_code::application_option_value_unexpected, std::string{name});
        if (!option->apply(configuration, value))
            throw invalid(fmt::format("{} applies only to {}", name, option->accepted_by));
    }
    return configuration;
}

auto launch_help_text() noexcept -> std::string_view {
    return R"(RetroDrive [subcommand] [options] (identical for client and headless executables)
Subcommands; with none, the client opens the menu:
  help                                    Show this text
  build-id                                Print the compatibility build ID
  create-saved-game <path>                Create a world in a new save directory
  load-game <path>                        Open a saved world (headless: validate and exit)
  multiplayer-join <host:port>            Join over IPv4 TCP (headless: observer)
  headless-server <port> <save_path>      Host, autosave terrain; Ctrl+C stops
  headless-simulate <ticks>               Run finite simulation without graphics
Options; values also as --option=value:
  --perf-capture                          Capture profiling data from startup through shutdown
  --data-patch <id>                       create-saved-game, headless-server: load the data patch after
                                          the root in a new world (repeatable, in order)
  --dev-wipe-incompatible-version-save    headless-server: delete a different-build save and start fresh
  --player-profile <name>                 multiplayer-join: the player profile to join as (default: default)
Environment variables, directories separated by ';', or on Linux also ':':
  RETRODRIVE_PATH_ASSETS, RETRODRIVE_PATH_DATA, RETRODRIVE_PATH_SHADERS
                                          Searched in order; default: beside the executable
  RETRODRIVE_PATH_CONFIG                  Client key, settings and saved remote hosts; default: cwd/config
  RETRODRIVE_PATH_LOGS                    Logs and profiler output; default: cwd/logs
  RETRODRIVE_PATH_SAVED_GAME              Root for menu-created saves; default: cwd/saved_game
  RETRODRIVE_PATH_CACHE                   Data patches downloaded when joining; default: cwd/cache
)";
}
