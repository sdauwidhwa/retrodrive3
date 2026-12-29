#pragma once
#include "gameplay/game_state.hpp"
#include <filesystem>
#include <map>
#include <memory>

class webassembly_module;
struct compiled_game_content;

// docs/game_data.md#scripts-built. Game information a script may read once granted.
enum class script_permission : uint8_t { read_factions };
// By script name: a world script's own, a data patch's "<data patch>:<script>".
using script_permissions = std::map<std::string, std::vector<script_permission>>;

struct script_chat_line {
    bool        wz_broadcast{}; // Otherwise to the caller only.
    std::string text;
};

class script_host {
public:
    script_host();
    ~script_host();
    // The scripts folder of every data patch of the active game data in load order, then
    // <world>/server_scripts, granted what the world's server_scripts/permissions.json names.
    // Problems are logged and leave the script out or ungranted.
    auto load(const std::filesystem::path& world_directory) -> void;
    auto command_names() const -> std::vector<std::string>;
    // Runs every script of the name that exports retrodrive_command, in load order, between ticks.
    // A fault disables the script until the world loads again; the caller is told either way.
    auto run_command(std::string_view name, std::string_view caller, std::string_view arguments, const game_state& game) -> std::vector<script_chat_line>;

private:
    struct script {
        std::string                         key; // As in permissions.json.
        std::string                         name;
        std::unique_ptr<webassembly_module> module;
        std::vector<script_permission>      granted;
        bool                                wz_disabled{};
    };
    std::vector<script> m_scripts;
};
// The caller as scripts see it: "<public key in hex>/<profile>".
auto script_caller(const player_identity& identity) -> std::string;
auto script_permission_name(script_permission permission) -> std::string_view;
// What the data patches' scripts ask for in their scripts/permissions.json.
auto requested_script_permissions(const compiled_game_content& content) -> script_permissions;
// Adds to the grants in <world>/server_scripts/permissions.json.
auto grant_script_permissions(const std::filesystem::path& world_directory, const script_permissions& permissions) -> void;
