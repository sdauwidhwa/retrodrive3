#include "runtime/launch.hpp"
#include "exception.hpp"
#include "gameplay/data_patch.hpp"
#include "gameplay/player_identity.hpp"
#include "network/tcp.hpp"
#include <array>
#include <charconv>
#include <cstdlib>
#include <fmt/format.h>
#include <ranges>

namespace {
auto invalid(std::string detail) -> engine_exception {
    return engine_exception(engine_error_code::application_option_value_invalid, std::move(detail));
}

auto validate_port(std::string_view text) -> void {
    unsigned   value{};
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    if (result.ec != std::errc{} || result.ptr != text.data() + text.size() || !value || value > 65535)
        throw invalid("headless-server: expected a TCP port of 1 to 65535");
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

constexpr auto mode_bit(launch_mode mode) -> uint32_t { return 1u << std::to_underlying(mode); }

struct subcommand_spec {
    std::string_view name;
    launch_mode      mode;
    size_t           value_count{};
    void             (*apply)(launch_configuration&, std::span<const std::string_view> values);
};
constexpr std::array k_subcommands{
    subcommand_spec{"help",              launch_mode::help,              0, [](launch_configuration&,     std::span<const std::string_view>) {}                                                        },
    subcommand_spec{"build-id",          launch_mode::build_id,          0, [](launch_configuration&,     std::span<const std::string_view>) {}                                                        },
    subcommand_spec{"create-saved-game", launch_mode::create_saved_game, 1, [](launch_configuration& app, std::span<const std::string_view> values) { app.options.create_saved_game_path = values[0]; }},
    subcommand_spec{"load-game",         launch_mode::load_game,         1, [](launch_configuration& app, std::span<const std::string_view> values) { app.options.load_game_path = values[0]; }        },
    subcommand_spec{"multiplayer-join",  launch_mode::multiplayer_join,  1, [](launch_configuration& app, std::span<const std::string_view> values) {
                        if (const auto problem = net::endpoint_problem(values[0]); !problem.empty())
                            throw invalid(fmt::format("multiplayer-join: {}", problem));
                        app.options.multiplayer_join_target = std::string{values[0]};
                    }                                                                         },
    subcommand_spec{"headless-server",   launch_mode::headless_server,   2, [](launch_configuration& app, std::span<const std::string_view> values) {
                        validate_port(values[0]);
                        app.options.headless_server_port      = std::string{values[0]};
                        app.options.headless_server_save_path = values[1];
                    }                                                                         },
    subcommand_spec{"headless-simulate", launch_mode::headless_simulate, 1, [](launch_configuration& app, std::span<const std::string_view> values) {
                        uint64_t   ticks{};
                        const auto parsed = std::from_chars(values[0].data(), values[0].data() + values[0].size(), ticks);
                        if (parsed.ec != std::errc{} || parsed.ptr != values[0].data() + values[0].size())
                            throw invalid("headless-simulate: expected an unsigned tick count");
                        app.options.headless_ticks = ticks;
                    }                                                                         },
};

struct option_spec {
    std::string_view name;
    bool             takes_value{};
    uint32_t         modes{}; // mode_bit of each subcommand that accepts it; 0 for every one.
    void             (*apply)(launch_configuration&, std::string_view value);
};
constexpr std::array k_options{
    option_spec{"--perf-capture",                       false, 0,                                                                                 [](launch_configuration& app, std::string_view) { app.options.perf_capture = true; }                      },
    option_spec{"--data-patch",                         true,  mode_bit(launch_mode::create_saved_game) | mode_bit(launch_mode::headless_server), [](launch_configuration& app, std::string_view value) {
                    if (!valid_data_patch_id(value))
                        throw invalid("--data-patch: expected a data patch ID of a-z, 0-9 and _");
                    app.options.data_patches.emplace_back(value);
                }                                                            },
    option_spec{"--dev-wipe-incompatible-version-save", false, mode_bit(launch_mode::headless_server),                                            [](launch_configuration& app, std::string_view) { app.options.dev_wipe_incompatible_version_save = true; }},
    option_spec{"--player-profile",                     true,  mode_bit(launch_mode::multiplayer_join),                                           [](launch_configuration& app, std::string_view value) {
                    if (!valid_player_profile(value))
                        throw invalid("--player-profile: expected 1 to 32 bytes of UTF-8 without control characters");
                    app.options.player_profile = std::string{value};
                }                                                            },
};
}

auto parse_launch_arguments(int argc, const char* const* argv) -> launch_configuration {
    launch_configuration configuration;
    configuration.paths.assets     = environment_paths("RETRODRIVE_PATH_ASSETS");
    configuration.paths.data       = environment_paths("RETRODRIVE_PATH_DATA");
    configuration.paths.shaders    = environment_paths("RETRODRIVE_PATH_SHADERS");
    configuration.paths.logs       = environment_paths("RETRODRIVE_PATH_LOGS");
    configuration.paths.config     = environment_paths("RETRODRIVE_PATH_CONFIG");
    configuration.paths.saved_game = environment_paths("RETRODRIVE_PATH_SAVED_GAME");
    configuration.paths.cache      = environment_paths("RETRODRIVE_PATH_CACHE");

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
        command->apply(configuration, std::span{values}.first(command->value_count));
        configuration.mode = command->mode;
    }

    for (; next < argc; ++next) {
        const std::string_view argument  = argv[next];
        const auto             separator = argument.find('=');
        const auto             name      = argument.substr(0, separator);
        const auto             option    = std::ranges::find(k_options, name, &option_spec::name);
        if (option == k_options.end())
            throw engine_exception(engine_error_code::unknown_application_option, fmt::format("{}; run help for the options", argument));
        if (option->modes && !(option->modes & mode_bit(configuration.mode))) {
            std::string accepted;
            for (const auto& command : k_subcommands)
                if (option->modes & mode_bit(command.mode))
                    accepted += fmt::format("{}{}", accepted.empty() ? "" : " or ", command.name);
            throw invalid(fmt::format("{} applies only to {}", name, accepted));
        }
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
        option->apply(configuration, value);
    }
    return configuration;
}

auto launch_help() noexcept -> std::string_view {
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
