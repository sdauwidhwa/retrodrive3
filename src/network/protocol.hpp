#pragma once
#include "gameplay/carry_model.hpp"
#include "gameplay/data_patch.hpp"
#include "gameplay/game_commands.hpp"
#include "gameplay/player_game_control_mode.hpp"
#include "gameplay/player_identity.hpp"
#include "gameplay/world_engine_settings.hpp"
#include "gameplay/world_game_rules.hpp"
#include "network/client_auth.hpp"
#include "network/tcp.hpp"
#include <string>
#include <variant>

namespace net {
// Messages are untagged serial binary; the build ID is the only compatibility check. Fixed across
// builds: the variant indices of hello (0), host_status_request (1), host_status (2) and rejected (3),
// the leading string of hello and rejected and all of host_status, so any build can identify a
// foreign peer, explain the refusal and list a foreign host.
// A TCP client then proves its key: the server answers with identity_challenge, the client with
// identity_proof. The in-process client is the local seat and is not challenged.
struct hello {
    std::string     build;
    player_identity identity;
};
// Sent instead of hello by a server list; the server answers with host_status and the client closes.
struct host_status_request {};
struct host_status {
    std::string build;
    std::string world_name;
    uint32_t    players_connected{};
};
struct identity_challenge {
    identity_challenge_nonce nonce{};
};
struct identity_proof {
    identity_signature signature{};
};
// The server's answer to an accepted hello. The client answers with game_data_request: it either has
// this game data, active or cached, or asks for the data patches, which arrive before welcome.
struct game_data_offer {
    std::vector<std::string> data_patches;   // In load order.
    uint64_t                 game_content{}; // compiled_game_content::hash
};
struct game_data_request {
    bool wz_download{};
};
struct welcome {
    player_id                        player{};
    uint64_t                         seed{};
    player_game_control_mode_allowed allowed_control_modes;
    carry_model                      carry{};
    world_engine_settings            engine;
    world_game_rules                 rules;
};
struct ready {};
struct rejected {
    std::string reason;
};
struct chunk_request {
    terrain_system::chunk_id id;
};
struct receipt {
    uint64_t        sequence{};
    command_receipt value;
};
struct vessel_layout {
    vessel_id        vessel{};
    structure_layout layout;
};
// Sent reliably when an actor's inventory revision changes, before the snapshot naming it.
struct container_contents {
    container_ref                   container;
    uint32_t                        revision{};
    std::vector<inventory_instance> inventories;
};
// Sent reliably when a vessel's storage revision changes, before the snapshot naming it.
struct vessel_contents {
    vessel_id            vessel{};
    uint32_t             revision{};
    vessel_contents_list parts;
};
// Finite deposits changed since the last message, in revision order.
struct deposit_states {
    std::vector<deposit_state> changed;
};
// Chat (docs/main.md#chat). A player says a line; the server sends it to every player as a
// chat_line. Sender 0 is the server itself: join and leave notices, later server scripts.
inline constexpr size_t k_chat_text_bytes_maximum = 512;
struct chat_say {
    std::string text;
};
struct chat_line {
    player_id   sender{};
    std::string sender_name; // The sender's profile; empty for the server.
    std::string text;
};
// Valid UTF-8 of 1 to k_chat_text_bytes_maximum bytes, without control characters.
auto        valid_chat_text(std::string_view text) -> bool;
inline auto serial_valid(const chat_say& value) -> bool { return valid_chat_text(value.text); }
inline auto serial_valid(const chat_line& value) -> bool { return valid_chat_text(value.text) && value.sender_name.size() <= k_player_profile_bytes_maximum; }
inline auto serial_valid(const container_contents& value) noexcept -> bool {
    return value.container.id && value.revision && value.container.kind == container_kind::character_walker;
}
inline auto serial_valid(const welcome& value) noexcept -> bool { return value.player != 0; }
inline auto serial_valid(const game_data_offer& value) noexcept -> bool {
    return !value.data_patches.empty() && value.data_patches.size() <= 256 && std::ranges::all_of(value.data_patches, [](const auto& id) { return valid_data_patch_id(id); });
}
inline auto serial_valid(const vessel_layout& value) noexcept -> bool { return value.vessel != 0; }
inline auto serial_valid(const vessel_contents& value) noexcept -> bool { return value.vessel != 0 && value.revision != 0; }
using message = std::variant<hello, host_status_request, host_status, rejected, welcome, ready, terrain_system::authoritative_region, chunk_request, terrain_system::authoritative_chunk, command_request, receipt, command_result, vessel_snapshot, vessel_layout, container_contents, deposit_states, game_data_offer, game_data_request, data_patch, identity_challenge, identity_proof, faction_roster, vessel_contents, chat_say, chat_line>;
static_assert(std::is_same_v<std::variant_alternative_t<0, message>, hello> && std::is_same_v<std::variant_alternative_t<1, message>, host_status_request> && std::is_same_v<std::variant_alternative_t<2, message>, host_status> && std::is_same_v<std::variant_alternative_t<3, message>, rejected>);
auto encode(const message& value) -> packet;
auto decode(std::span<const uint8_t> bytes) -> message;
}
