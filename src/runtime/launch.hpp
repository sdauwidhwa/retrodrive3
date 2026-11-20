#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// path_config::saved_game is a folder that can hold *multiple* saved games (each its own
// subdirectory) — not a single save itself. There's no save-management UI yet to list/pick among
// them, so callers that need one resolve a specific slot within it themselves (see app.cpp's
// resolve_save_slot_path) rather than treating this path as a save directory directly.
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
                pwd / "src" / "target-client" / "graphics" / "shaders",
                pwd / "shaders",
                pwd.parent_path() / "src" / "target-client" / "graphics" / "shaders",
                pwd.parent_path() / "shaders",
                pwd.parent_path().parent_path() / "src" / "target-client" / "graphics" / "shaders",
                pwd.parent_path().parent_path() / "shaders",
            };
            shaders.push_back(first_existing(candidates, pwd / "shaders"));
        }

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
