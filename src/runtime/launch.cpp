#include "runtime/launch.hpp"
#include "exception.hpp"
#include "gameplay/data_patch.hpp"
#include <array>
#include <charconv>

namespace {
auto validate_port(std::string_view text) -> void {
    unsigned   value{};
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    if (result.ec != std::errc{} || result.ptr != text.data() + text.size() || !value || value > 65535)
        throw engine_exception(engine_error_code::application_option_value_invalid, "expected TCP port 1..65535");
}
auto resolve_launch_mode(const launch_options& options) -> launch_mode {
    int         count  = 0;
    launch_mode result = launch_mode::menu;
    const auto  select = [&](bool enabled, launch_mode mode) { if (enabled) { ++count; result = mode; } };
    select(bool(options.load_game_path), launch_mode::load_game);
    select(bool(options.create_saved_game_path), launch_mode::create_saved_game);
    select(bool(options.multiplayer_join_target), launch_mode::multiplayer_join);
    select(bool(options.headless_server_port), launch_mode::headless_server);
    select(bool(options.headless_ticks), launch_mode::headless_simulate);
    select(options.print_build_id, launch_mode::build_id);
    select(options.show_help, launch_mode::help);
    if (count > 1)
        throw engine_exception(engine_error_code::application_launch_mode_conflict);
    return result;
}
}

auto parse_launch_arguments(int argc, const char* const* argv) -> launch_configuration {
    launch_configuration configuration;
    struct option_spec {
        std::string_view name;
        bool             takes_value{false};
        bool             takes_second_value{false}; // only --headless-server sets this
        void             (*apply)(launch_configuration&, std::string_view value, std::string_view value2);
    };

    static constexpr std::array option_specs{
        option_spec{"--dev-wipe-incompatible-version-save", false, false, [](launch_configuration& app, std::string_view,       std::string_view) {
                        app.options.dev_wipe_incompatible_version_save = true;
                    }                                               },
        option_spec{"--help",                               false, false, [](launch_configuration& app, std::string_view,       std::string_view) { app.options.show_help = true; }          },
        option_spec{"--build-id",                           false, false, [](launch_configuration& app, std::string_view,       std::string_view) { app.options.print_build_id = true; }     },
        option_spec{"--profile",                            false, false, [](launch_configuration& app, std::string_view,       std::string_view) { app.options.profile = true; }            },
        option_spec{"--headless-simulate",                  true,  false, [](launch_configuration& app, std::string_view value, std::string_view) {
                        uint64_t   ticks{};
                        const auto parsed = std::from_chars(value.data(), value.data() + value.size(), ticks);
                        if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size())
                            throw engine_exception(engine_error_code::application_option_value_invalid, "--headless-simulate: expected an unsigned tick count");
                        app.options.headless_ticks = ticks;
                    }                                         },
        option_spec{"--path-assets",                        true,  false, [](launch_configuration& app, std::string_view v,     std::string_view) { app.paths.assets.emplace_back(v); }      },
        option_spec{"--path-data",                          true,  false, [](launch_configuration& app, std::string_view v,     std::string_view) { app.paths.data.emplace_back(v); }        },
        option_spec{"--path-shaders",                       true,  false, [](launch_configuration& app, std::string_view v,     std::string_view) { app.paths.shaders.emplace_back(v); }     },
        option_spec{"--path-logs",                          true,  false, [](launch_configuration& app, std::string_view v,     std::string_view) { app.paths.logs.emplace_back(v); }        },
        option_spec{"--path-config",                        true,  false, [](launch_configuration& app, std::string_view v,     std::string_view) { app.paths.config.emplace_back(v); }      },
        option_spec{"--path-saved-game",                    true,  false, [](launch_configuration& app, std::string_view v,     std::string_view) { app.paths.saved_game.emplace_back(v); }  },
        option_spec{"--path-cache",                         true,  false, [](launch_configuration& app, std::string_view v,     std::string_view) { app.paths.cache.emplace_back(v); }       },
        option_spec{"--data-patch",                         true,  false, [](launch_configuration& app, std::string_view v,     std::string_view) {
                        if (!valid_data_patch_id(v))
                            throw engine_exception(engine_error_code::application_option_value_invalid, "--data-patch: expected a data patch ID of a-z, 0-9 and _");
                        app.options.data_patches.emplace_back(v);
                    }                                             },
        option_spec{"--load-game",                          true,  false, [](launch_configuration& app, std::string_view v,     std::string_view) { app.options.load_game_path = v; }        },
        option_spec{"--create-saved-game",                  true,  false, [](launch_configuration& app, std::string_view v,     std::string_view) { app.options.create_saved_game_path = v; }},
        option_spec{"--multiplayer-join",                   true,  false, [](launch_configuration& app, std::string_view v,     std::string_view) {
                        const auto separator = v.rfind(':');
                        if (separator == std::string_view::npos || !separator)
                            throw engine_exception(engine_error_code::application_option_value_invalid, "--multiplayer-join: expected host:port (IPv4 or DNS)");
                        validate_port(v.substr(separator + 1));
                        app.options.multiplayer_join_target = std::string(v);
                    }                                             },
        option_spec{"--headless-server",                    true,  true,  [](launch_configuration& app, std::string_view v,     std::string_view v2) {
                        validate_port(v);
                        app.options.headless_server_port      = std::string(v);
                        app.options.headless_server_save_path = v2;
                    }                                             },
    };

    for (int next = 1; next < argc; ++next) {
        std::string_view argument  = std::string_view{argv[next]};
        const auto       separator = argument.find('=');
        const auto       option    = argument.substr(0, separator);

        const option_spec* spec = nullptr;
        for (const auto& candidate : option_specs) {
            if (candidate.name == option) {
                spec = &candidate;
                break;
            }
        }
        if (spec == nullptr)
            throw engine_exception(engine_error_code::unknown_application_option, std::string{argv[next]});

        std::string_view value;
        if (spec->takes_value) {
            if (separator != std::string_view::npos) {
                value = argument.substr(separator + 1);
            } else if (++next < argc && !std::string_view{argv[next]}.starts_with("--")) {
                value = std::string_view{argv[next]};
            }
            if (value.empty())
                throw engine_exception(engine_error_code::application_option_value_missing, std::string(option));
        } else if (separator != std::string_view::npos) {
            throw engine_exception(engine_error_code::application_option_value_unexpected, std::string(option));
        }

        std::string_view value2;
        if (spec->takes_second_value) {
            // The `=` form only ever supplies the first value — the second is always the next
            // bare token, same as every other value this parser consumes.
            if (++next >= argc || std::string_view{argv[next]}.empty() || std::string_view{argv[next]}.starts_with("--"))
                throw engine_exception(engine_error_code::application_option_value_missing, std::string(option));
            value2 = std::string_view{argv[next]};
        }

        spec->apply(configuration, value, value2);
    }


    configuration.mode = resolve_launch_mode(configuration.options);
    if (configuration.options.dev_wipe_incompatible_version_save && configuration.mode != launch_mode::headless_server && configuration.mode != launch_mode::help)
        throw engine_exception(engine_error_code::application_option_value_invalid, "--dev-wipe-incompatible-version-save requires --headless-server <port> <save_path>");
    if (!configuration.options.data_patches.empty() && configuration.mode != launch_mode::create_saved_game && configuration.mode != launch_mode::headless_server && configuration.mode != launch_mode::help)
        throw engine_exception(engine_error_code::application_option_value_invalid, "--data-patch requires --create-saved-game <path> or --headless-server <port> <save_path>");
    return configuration;
}

auto launch_help() noexcept -> std::string_view {
    return R"(RetroDrive options (identical for client and headless executables):
  --help                                  Show these options
  --build-id                              Print the compatibility build ID
  --profile                               Capture profiling data from startup through shutdown
  --path-assets <path>                     Asset search path (repeatable)
  --path-data <path>                       Game data search path (repeatable)
  --path-shaders <path>                    Shader search path (repeatable)
  --path-logs <path>                       Logs/profiler output directory
  --path-config <path>                     Configuration search path
  --path-saved-game <path>                 Root for save slots
  --path-cache <path>                      Directory for data patches downloaded when joining
  --load-game <path>                       Open a saved world (headless: validate and exit)
  --create-saved-game <path>               Create a world in a new save directory
  --multiplayer-join <host:port>           Join over IPv4 TCP (headless: observer)
  --headless-server <port> <save_path>     Host, autosave terrain; Ctrl+C stops
  --dev-wipe-incompatible-version-save    With --headless-server, delete a different-build save and start fresh
  --data-patch <id>                        Load the data patch after the root in a world created by
                                           --create-saved-game or --headless-server (repeatable, in order)
  --headless-simulate <ticks>              Run finite simulation without graphics
With no mode, open the menu (requires client presentation support).
Modes are mutually exclusive. Values support --option=value; the second
--headless-server value is a separate argument. Terrain chunks are fixed at
32 cells per axis as part of the world format; there is no chunk-size option.
)";
}
