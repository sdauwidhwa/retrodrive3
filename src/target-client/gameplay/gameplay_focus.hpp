#pragma once

#include "gameplay/player_game_control_mode.hpp"
#include "gameplay/vessel.hpp"

struct gameplay_focus {
    player_game_control_mode mode{player_game_control_mode::fixed};
    character_walker_id      character{};
    bool                     operator==(const gameplay_focus&) const = default;
};

// What Gameplay assets lists.
enum class gameplay_asset_kind { vessel,
                                 character };
struct gameplay_asset {
    gameplay_asset_kind kind{};
    uint64_t            id{};
    auto                operator<=>(const gameplay_asset&) const = default;
};
inline auto gameplay_asset_name(gameplay_asset asset) -> std::string {
    return fmt::format("{} {}", asset.kind == gameplay_asset_kind::vessel ? "Vessel" : "Character", asset.id);
}

inline auto default_gameplay_focus(player_game_control_mode_allowed allowed_control_modes) -> gameplay_focus {
    return {allowed_control_modes.wz_debug_free_camera ? player_game_control_mode::spectator : player_game_control_mode::fixed};
}

// A player walks its player characters; the free camera is the host's debug option.
inline auto allows_focus(player_game_control_mode_allowed allowed_control_modes, uint64_t player, const vessel_snapshot& snapshot, gameplay_focus focus) -> bool {
    switch (focus.mode) {
    case player_game_control_mode::walker: {
        const auto walker = std::ranges::find(snapshot.character_walkers, focus.character, &character_walker_state::id);
        return walker != snapshot.character_walkers.end() && allowed_control_modes.piloting && player && walker->player == player;
    }
    case player_game_control_mode::spectator:
        return !focus.character && allowed_control_modes.wz_debug_free_camera;
    case player_game_control_mode::fixed:
        return !focus.character;
    }
    return false;
}

inline auto focus_label(gameplay_focus focus) -> std::string {
    switch (focus.mode) {
    case player_game_control_mode::spectator:
        return "Debug free camera";
    case player_game_control_mode::fixed:
        return "Fixed view";
    case player_game_control_mode::walker:
        return fmt::format("Walk as character {}", focus.character);
    }
    throw std::logic_error("unknown gameplay mode");
}
