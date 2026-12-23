#pragma once

#include "gameplay/player_identity.hpp"
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

// Read from the environment variables RETRODRIVE_PATH_ASSETS, _DATA, _SHADERS, _LOGS, _CONFIG,
// _SAVED_GAME and _CACHE, each a list of directories separated by k_path_list_separators; an unset
// variable takes its default. Assets, data and shaders are searched in order; the others use the
// first. saved_game contains menu-created slots; save paths given to a subcommand are independent of it.
struct path_config {
    std::vector<std::filesystem::path> assets, data, shaders, logs, config, saved_game, cache;
};

// One per subcommand; launch_menu when there is none.
struct launch_menu {};
struct launch_help {};
struct launch_build_id {};
struct launch_create_saved_game {
    std::filesystem::path    directory;
    std::vector<std::string> data_patches; // After the root.
};
struct launch_load_game {
    std::filesystem::path directory;
};
struct launch_multiplayer_join {
    std::string endpoint; // Valid host:port.
    std::string player_profile{k_default_player_profile};
};
struct launch_headless_server {
    uint16_t                 port{};
    std::filesystem::path    directory;
    std::vector<std::string> data_patches; // After the root, for a world created here.
    bool                     wz_dev_wipe_incompatible_version_save{};
};
struct launch_headless_simulate {
    uint64_t ticks{};
};
using launch_command = std::variant<launch_menu, launch_help, launch_build_id, launch_create_saved_game, launch_load_game, launch_multiplayer_join, launch_headless_server, launch_headless_simulate>;

struct launch_configuration {
    path_config    paths;
    launch_command command;
    bool           wz_perf_capture{};
};
// Parse and validate the complete argument list and the path environment variables in both products,
// before any runtime side effects.
auto parse_launch_arguments(int argc, const char* const* argv) -> launch_configuration;
auto launch_help_text() noexcept -> std::string_view;
