#pragma once

#include "engine/core/thread_pool.hpp"

#include <array>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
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
                pwd / "src" / "engine" / "graphics" / "shaders",
                pwd / "shaders",
                pwd.parent_path() / "src" / "engine" / "graphics" / "shaders",
                pwd.parent_path() / "shaders",
                pwd.parent_path().parent_path() / "src" / "engine" / "graphics" / "shaders",
                pwd.parent_path().parent_path() / "shaders",
            };
            shaders.push_back(first_existing(candidates, pwd / "shaders"));
        }

        if (logs.empty()) {
            // Unlike assets/shaders (search for an existing directory), this is a *write*
            // directory the engine creates for itself — one sensible default, no candidate
            // search. First real consumer: engine/log and engine/perf's per-thread output files.
            logs.push_back(pwd / "logs");
        }
        {
            std::error_code error_code;
            std::filesystem::create_directories(logs.front(), error_code); // best-effort; a failure here is not fatal to startup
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
    std::optional<std::string>           multiplayer_join_target;  // raw "ip:port", unparsed — no networking yet
    std::optional<std::string>           headless_server_port;     // raw, unparsed — no networking yet
    std::optional<std::filesystem::path> headless_server_save_path;
};

class application {
public:
    static auto initialize(int argc, const char** argv) -> application&;
    static auto instance() -> application&;
    static auto wz_is_initialized() noexcept -> bool;
    static auto shutdown() noexcept -> void;

    application(const application&)                    = delete;
    application(application&&)                         = delete;
    auto operator=(const application&) -> application& = delete;
    auto operator=(application&&) -> application&      = delete;
    ~application()                                     = default;

    void run();

private:
    application() = default;

    void parse_and_save_process_args(int argc, const char** argv);

    path_config              paths;
    launch_options           options;
    std::vector<std::string> args;

    // General-purpose background worker pool (see thread_pool's own class comment) — an
    // application-wide resource rather than something owned per-game-session, since it has no
    // opinion on what kind of work it runs. Nothing currently submits to it (the terrain generation
    // system this was originally added for has been removed), but it's threaded through
    // render_tick as a call site for whatever future gameplay content needs background work.
    // Because this outlives any individual game_state, run() must still call
    // background_thread_pool.shutdown() explicitly before its local `state` gets destroyed, in case
    // a future consumer submits tasks that capture pointers into it — see thread_pool's own
    // lifetime-ordering comment for why relying on this member's destructor alone would be too late.
    thread_pool background_thread_pool;
};
