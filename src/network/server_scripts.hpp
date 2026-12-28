#pragma once
#include "gameplay/game_state.hpp"
#include <filesystem>
#include <map>
#include <memory>

class webassembly_module;
namespace net {
// docs/game_data.md#server-scripts. Game information a script may read once the server owner
// grants it in the world's server_scripts/permissions.json.
enum class server_script_permission : uint8_t { read_factions };
using server_script_permissions = std::map<std::string, std::vector<server_script_permission>>;

struct server_script_line {
    bool        wz_broadcast{}; // Otherwise to the caller only.
    std::string text;
};

class server_scripts {
public:
    server_scripts();
    ~server_scripts();
    // Every <name>.wasm in <world>/server_scripts, and its permissions.json. Problems are logged
    // and leave the script out or ungranted.
    auto load(const std::filesystem::path& world_directory) -> void;
    auto names() const -> std::vector<std::string>;
    // Runs a script for a chat command, between ticks. A fault disables the script until the
    // world loads again; the caller is told either way.
    auto run(std::string_view name, std::string_view caller, std::string_view arguments, const game_state& game) -> std::vector<server_script_line>;

private:
    struct script {
        std::unique_ptr<webassembly_module>   module;
        std::vector<server_script_permission> granted;
        bool                                  wz_disabled{};
    };
    std::map<std::string, script, std::less<>> m_scripts;
};
// The caller as scripts see it: "<public key in hex>/<profile>".
auto server_script_caller(const player_identity& identity) -> std::string;
}
