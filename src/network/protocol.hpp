#pragma once
#include "gameplay/carry_model.hpp"
#include "gameplay/data_patch.hpp"
#include "gameplay/game_commands.hpp"
#include "gameplay/player_game_control_mode.hpp"
#include "gameplay/player_identity.hpp"
#include "gameplay/world_engine_settings.hpp"
#include "network/tcp.hpp"
#include <string>
#include <variant>

namespace net {
// Messages are untagged serial binary; the build ID is the only compatibility check. Fixed across
// builds: the variant indices of hello (0) and rejected (3) and their leading string, so any build
// can identify a foreign peer and explain the refusal.
struct hello {
    std::string build;
    owner_key   credential{};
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
    vessel_id             vessel{};
    structure_rigid_group group;
};
// Sent reliably when an actor's inventory revision changes, before the snapshot naming it.
struct container_contents {
    container_ref                   container;
    uint32_t                        revision{};
    std::vector<inventory_instance> inventories;
};
// Finite deposits changed since the last message, in revision order.
struct deposit_states {
    std::vector<deposit_state> changed;
};
inline auto serial_valid(const container_contents& value) noexcept -> bool {
    return value.container.id && value.revision && (value.container.kind == container_kind::character_walker || value.container.kind == container_kind::cargo_crate);
}
inline auto serial_valid(const welcome& value) noexcept -> bool { return value.player != 0; }
inline auto serial_valid(const game_data_offer& value) noexcept -> bool {
    return !value.data_patches.empty() && value.data_patches.size() <= 256 && std::ranges::all_of(value.data_patches, [](const auto& id) { return valid_data_patch_id(id); });
}
inline auto serial_valid(const vessel_layout& value) noexcept -> bool { return value.vessel != 0; }
using message = std::variant<hello, welcome, ready, rejected, terrain_system::authoritative_region, chunk_request, terrain_system::authoritative_chunk, command_request, receipt, command_result, vessel_snapshot, vessel_layout, container_contents, deposit_states, game_data_offer, game_data_request, data_patch>;
static_assert(std::is_same_v<std::variant_alternative_t<0, message>, hello> && std::is_same_v<std::variant_alternative_t<3, message>, rejected>);
auto encode(const message& value) -> packet;
auto decode(std::span<const uint8_t> bytes) -> message;
}
