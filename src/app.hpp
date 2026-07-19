#pragma once

#include "engine/exception.hpp"

#include <array>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

class path_config {
public:
    using path_t = std::filesystem::path;

    std::vector<path_t> assets;
    std::vector<path_t> shaders;
    std::vector<path_t> logs;
    std::vector<path_t> config;
    std::vector<path_t> saved_game;

    void fill_default() {
        auto pwd = std::filesystem::current_path();

        auto first_existing = [](std::span<const path_t> candidates, path_t fallback) {
            for (const auto& candidate : candidates) {
                if (std::filesystem::exists(candidate)) {
                    return candidate;
                }
            }
            return fallback;
        };

        if (assets.empty()) {
            const std::array candidates{
                pwd / "assets",
                pwd.parent_path() / "assets",
                pwd.parent_path().parent_path() / "assets",
            };
            assets.push_back(first_existing(candidates, pwd / "assets"));
        }

        if (shaders.empty()) {
            const std::array candidates{
                pwd / "src" / "engine" / "graphics" / "shaders",
                pwd / "shaders",
                pwd.parent_path() / "src" / "engine" / "graphics" / "shaders",
                pwd.parent_path() / "shaders",
                pwd.parent_path().parent_path() / "src" / "engine" / "graphics" / "shaders",
                pwd.parent_path().parent_path() / "shaders",
            };
            shaders.push_back(first_existing(candidates, pwd / "shaders"));
        }
    }
};

class application {
    path_config              paths;
    std::vector<std::string> args;

public:
    static auto instance() -> application&;
    void        run();
    void        parse_and_save_process_args(int argc, const char** argv) {
        args.clear();
        args.reserve(argc);
        for (int i = 0; i < argc; i++) {
            args.push_back(argv[i]);
        }

        struct option_spec {
            std::string_view name;
            bool             takes_value;
            void             (*apply)(path_config&, std::string_view);
        };

        static constexpr std::array option_specs{
            option_spec{"--assets",     true, [](path_config& paths, std::string_view value) { paths.assets.emplace_back(value); }    },
            option_spec{"--shaders",    true, [](path_config& paths, std::string_view value) { paths.shaders.emplace_back(value); }   },
            option_spec{"--logs",       true, [](path_config& paths, std::string_view value) { paths.logs.emplace_back(value); }      },
            option_spec{"--config",     true, [](path_config& paths, std::string_view value) { paths.config.emplace_back(value); }    },
            option_spec{"--saved-game", true, [](path_config& paths, std::string_view value) { paths.saved_game.emplace_back(value); }},
        };

        paths = {};
        for (int next = 1; next < argc; ++next) {
            std::string_view argument  = args[next];
            const auto       separator = argument.find('=');
            const auto       option    = argument.substr(0, separator);

            const option_spec* spec = nullptr;
            for (const auto& candidate : option_specs) {
                if (candidate.name == option) {
                    spec = &candidate;
                    break;
                }
            }
            if (spec == nullptr) {
                throw engine_exception(engine_error_code::unknown_application_option, args[next]);
            }

            std::string_view value;
            if (spec->takes_value) {
                if (separator != std::string_view::npos) {
                    value = argument.substr(separator + 1);
                } else if (++next < argc) {
                    value = args[next];
                }
                if (value.empty()) {
                    throw engine_exception(engine_error_code::application_option_value_missing, std::string(option));
                }
            } else if (separator != std::string_view::npos) {
                throw engine_exception(engine_error_code::application_option_value_unexpected, std::string(option));
            }

            spec->apply(paths, value);
        }

        paths.fill_default();
    }
};
