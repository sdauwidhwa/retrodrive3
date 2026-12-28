#pragma once
#include "gameplay/game_content.hpp"
#include "gameplay/game_state.hpp"
#include "gameplay/world_checkpoint.hpp"
#include "network/protocol.hpp"
#include <filesystem>

class thread_pool;
namespace net {
// Local command context lets presentation associate a rejection with the action that sent it.
struct client_receipt : receipt {
    game_command submitted;
};

class client_session;
// What a saved world holds, read without loading it.
struct world_summary {
    std::optional<world_options> options; // Empty when this build cannot read the save.
    std::vector<std::string>     data_patches;
    std::string                  problem;
    uint64_t                     tick{};
    size_t                       vessels{}, character_walkers{};
};
// Owns the authority in both the combined executable and the headless executable.
class server_session {
public:
    // Loads and activates the vanilla data patches unless given the game data.
    explicit server_session(uint64_t seed, player_game_control_mode_allowed allowed_control_modes = {}, carry_model carry = {}, std::shared_ptr<const compiled_game_content> content = {}, world_engine_settings engine = {}, world_game_rules rules = {});
    std::string name; // Saved with the world.
    ~server_session();
    auto        listen(uint16_t port) -> void;
    auto        port() const -> uint16_t;
    auto        pump(thread_pool& workers) -> void;
    auto        tick(thread_pool& workers) -> void;
    auto        state() const -> const game_state&;
    // A chat line from the server itself to every player.
    auto        broadcast(std::string text) -> void;
    auto        save_world(const std::filesystem::path& directory) const -> void;
    // Without content the world uses the vanilla data patches.
    static auto create_world(const std::filesystem::path& directory, const world_options& options, std::shared_ptr<const compiled_game_content> content = {}) -> std::unique_ptr<server_session>;
    // changes replaces the options that may change: the allowed modes and the name. A world created
    // here, for new_world_seed, loads new_world_data_patches; a saved world keeps its own.
    static auto load_world(const std::filesystem::path& directory, std::optional<uint64_t> new_world_seed = {}, bool wipe_incompatible_build = false, const std::optional<world_options>& changes = {}, std::span<const std::string> new_world_data_patches = k_vanilla_data_patches) -> std::unique_ptr<server_session>;
    static auto inspect_world(const std::filesystem::path& directory) -> world_summary;

private:
    friend class client_session;
    struct impl;
    std::unique_ptr<impl> m_impl;
};
class client_session {
public:
    static auto local(uint64_t seed, player_game_control_mode_allowed allowed_control_modes = {}) -> std::unique_ptr<client_session>;
    static auto local(std::unique_ptr<server_session> authority) -> std::unique_ptr<client_session>;
    // Downloaded data patches are cached under cache; empty keeps them in memory only.
    static auto connect(std::string_view endpoint, const client_signing_key& key, std::string_view profile, const std::filesystem::path& cache = {}) -> std::unique_ptr<client_session>;
    ~client_session();
    auto pump(thread_pool& workers) -> void;
    auto save_local(const std::filesystem::path& directory) const -> void;
    auto tick_local(thread_pool& workers) -> void;
    auto wz_local() const noexcept -> bool;
    auto ready() const noexcept -> bool;
    auto player() const -> player_id;
    auto state() -> game_state&;
    // Intent only. Receipt/result arrive asynchronously through pump; IDs come from the server.
    auto submit(game_command command) -> void;
    auto set_control(game_command command) -> void; // Coalesced: the latest replaces any unsent control.
    auto say(std::string text) -> void;
    auto take_chat_lines() -> std::vector<chat_line>;
    auto take_receipts() -> std::vector<client_receipt>;
    auto take_results() -> std::vector<command_result>;
    auto request_chunk(terrain_system::chunk_id id) -> void;

private:
    struct impl;
    explicit client_session(std::unique_ptr<impl> value);
    std::unique_ptr<impl> m_impl;
};
}
