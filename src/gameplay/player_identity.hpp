#pragma once
#include <array>
#include <cstdint>
#include <string>
#include <string_view>

using player_public_key = std::array<uint8_t, 32>; // Ed25519.

// A player profile in a saved world: a client's key and a profile name it chose. One key may hold
// several profiles on one server.
struct player_identity {
    player_public_key key{};
    std::string       profile;
    auto              operator<=>(const player_identity&) const = default;
};
inline constexpr size_t            k_player_profile_bytes_maximum = 32;
inline constexpr std::string_view  k_default_player_profile       = "default";
// The all-zero key is no valid Ed25519 key. Only the in-process transport may use it, for the
// portable single-player seat.
inline constexpr player_public_key k_local_player_public_key{};
inline constexpr std::string_view  k_local_player_profile = "Host";
inline auto                        local_player_identity() -> player_identity { return {k_local_player_public_key, std::string{k_local_player_profile}}; }

// Valid UTF-8 of 1 to k_player_profile_bytes_maximum bytes, without control characters.
auto valid_player_profile(std::string_view profile) -> bool;
