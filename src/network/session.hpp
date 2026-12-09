#pragma once
#include "gameplay/game_state.hpp"
#include "network/protocol.hpp"
#include <filesystem>

class thread_pool;
namespace net {
// Local command context lets presentation associate a rejection with the action that sent it.
struct client_receipt : receipt {
    game_command submitted;
};

class client_session;
// Owns the authority in both the combined executable and the headless executable.
class server_session {
public:
    explicit server_session(uint64_t seed, player_game_control_mode_allowed allowed_control_modes = {});
    ~server_session();
    auto        listen(uint16_t port) -> void;
    auto        port() const -> uint16_t;
    auto        pump(thread_pool& workers) -> void;
    auto        tick() -> void;
    auto        state() const -> const game_state&;
    auto        save_world(const std::filesystem::path& directory) const -> void;
    static auto create_world(const std::filesystem::path& directory, uint64_t seed) -> std::unique_ptr<server_session>;
    static auto load_world(const std::filesystem::path& directory, std::optional<uint64_t> new_world_seed = {}, bool wipe_incompatible_build = false) -> std::unique_ptr<server_session>;

private:
    friend class client_session;
    struct impl;
    std::unique_ptr<impl> m_impl;
};
class client_session {
public:
    static auto local(uint64_t seed, player_game_control_mode_allowed allowed_control_modes = {}) -> std::unique_ptr<client_session>;
    static auto local(std::unique_ptr<server_session> authority) -> std::unique_ptr<client_session>;
    static auto connect(std::string_view endpoint, owner_key credential = {}) -> std::unique_ptr<client_session>;
    ~client_session();
    auto pump(thread_pool& workers) -> void;
    auto save_local(const std::filesystem::path& directory) const -> void;
    auto tick_local() -> void;
    auto ready() const noexcept -> bool;
    auto player() const -> player_id;
    auto state() -> game_state&;
    // Intent only. Receipt/result arrive asynchronously through pump; IDs come from the server.
    auto submit(game_command command) -> void;
    auto set_control(game_command command) -> void; // Coalesced: the latest replaces any unsent control.
    auto take_receipts() -> std::vector<client_receipt>;
    auto take_results() -> std::vector<command_result>;
    auto request_chunk(terrain_system::chunk_id id) -> void;

private:
    struct impl;
    explicit client_session(std::unique_ptr<impl> value);
    std::unique_ptr<impl> m_impl;
};
}
