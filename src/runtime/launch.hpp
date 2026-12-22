#pragma once

#include "utils/platform_specific.hpp"
#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// saved_game contains menu-created slots. Explicit CLI slot paths are independent of this root.
class path_config {
public:
    using path_t = std::filesystem::path;

    std::vector<path_t> assets;
    std::vector<path_t> data;
    std::vector<path_t> shaders;
    std::vector<path_t> logs;
    std::vector<path_t> config;
    std::vector<path_t> saved_game;
    std::vector<path_t> cache;

    void fill_default() {
        auto pwd = std::filesystem::current_path();

        if (assets.empty())
            assets.push_back(executable_directory() / "assets");
        if (data.empty())
            data.push_back(executable_directory() / "data");
        if (shaders.empty())
            shaders.push_back(executable_directory() / "shaders");

        if (config.empty())
            config.push_back(pwd / "config");

        if (logs.empty()) {
            // Unlike assets/shaders (search for an existing directory), this is a *write*
            // directory the engine creates for itself — one sensible default, no candidate
            // search. First real consumer: log and perf's per-thread output files.
            logs.push_back(pwd / "logs");
        }

        if (saved_game.empty()) {
            // Same reasoning as logs above — a write target the engine picks a sensible default
            // for rather than searching candidates for, since there's nothing to find on a fresh
            // install. This is the folder new saves are created *inside*, not a save itself.
            saved_game.push_back(pwd / "saved_game");
        }

        // Data patches downloaded when joining a game, kept for the next join.
        if (cache.empty())
            cache.push_back(pwd / "cache");
    }
};

// What a CLI invocation resolved to. All of these are independent of path_config::saved_game
// (above) and of each other: --load-game/--create-saved-game each carry their own explicit path,
// not a slot name within path_config::saved_game.
struct launch_options {
    std::optional<std::filesystem::path> load_game_path;
    std::optional<std::filesystem::path> create_saved_game_path;
    std::optional<std::string>           multiplayer_join_target; // validated IPv4/DNS host:port
    std::optional<std::string>           headless_server_port;    // validated decimal TCP port
    std::optional<std::filesystem::path> headless_server_save_path;
    std::optional<uint64_t>              headless_ticks;
    std::vector<std::string>             data_patches; // After the root, for a world created here.
    bool                                 dev_wipe_incompatible_version_save{};
    bool                                 profile{};
    bool                                 print_build_id{};
    bool                                 show_help{};
};


enum class launch_mode { menu,
                         load_game,
                         create_saved_game,
                         multiplayer_join,
                         headless_server,
                         headless_simulate,
                         build_id,
                         help };
struct launch_configuration {
    path_config    paths;
    launch_options options;
    launch_mode    mode{launch_mode::menu};
};
// Parse and validate the complete argument list in both products, before any runtime side effects.
auto parse_launch_arguments(int argc, const char* const* argv) -> launch_configuration;
auto launch_help() noexcept -> std::string_view;
