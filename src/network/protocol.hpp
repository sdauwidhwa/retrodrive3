#pragma once
#include "gameplay/game_commands.hpp"
#include "gameplay/player_game_control_mode.hpp"
#include "gameplay/player_identity.hpp"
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
struct welcome {
    player_id                        player{};
    uint64_t                         seed{};
    player_game_control_mode_allowed allowed_control_modes;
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
inline auto serial_valid(const welcome& value) noexcept -> bool { return value.player != 0; }
inline auto serial_valid(const vessel_layout& value) noexcept -> bool { return value.vessel != 0; }
using message = std::variant<hello, welcome, ready, rejected, terrain_system::authoritative_region, chunk_request, terrain_system::authoritative_chunk, command_request, receipt, command_result, vessel_snapshot, vessel_layout>;
static_assert(std::is_same_v<std::variant_alternative_t<0, message>, hello> && std::is_same_v<std::variant_alternative_t<3, message>, rejected>);
auto encode(const message& value) -> packet;
auto decode(std::span<const uint8_t> bytes) -> message;
}
