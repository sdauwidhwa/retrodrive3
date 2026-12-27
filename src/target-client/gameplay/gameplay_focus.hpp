#pragma once

#include "gameplay/player_game_control_mode.hpp"
#include "gameplay/vessel.hpp"

struct gameplay_focus {
    player_game_control_mode mode{player_game_control_mode::spectator};
    vessel_id                vessel{}; // Spectator may follow a vessel. Pilot requires one; build without one places a new vessel's first part.
    character_walker_id      character{};
    bool                     operator==(const gameplay_focus&) const = default;
};

inline auto default_gameplay_focus(player_game_control_mode_allowed allowed_control_modes) -> gameplay_focus {
    if (allowed_control_modes.spectator)
        return {player_game_control_mode::spectator};
    return {player_game_control_mode::fixed};
}

// A player walks its player characters, and pilots and builds its faction's vessels.
inline auto allows_focus(player_game_control_mode_allowed allowed_control_modes, uint64_t player, uint64_t faction, const vessel_snapshot& snapshot, gameplay_focus focus) -> bool {
    const auto& vessels = snapshot.vessels;
    if (focus.mode == player_game_control_mode::walker) {
        const auto walker = std::ranges::find(snapshot.character_walkers, focus.character, &character_walker_state::id);
        return !focus.vessel && walker != snapshot.character_walkers.end() && allowed_control_modes.piloting && player && walker->player == player;
    }
    if (focus.character)
        return false;
    if (focus.vessel) {
        const auto vessel = std::ranges::find(vessels, focus.vessel, &vessel_state::id);
        if (vessel == vessels.end())
            return false;
        if (focus.mode == player_game_control_mode::build)
            return allowed_control_modes.spectator && faction && vessel->faction == faction;
        if (focus.mode == player_game_control_mode::pilot)
            return allowed_control_modes.piloting && faction && vessel->faction == faction;
        return focus.mode == player_game_control_mode::spectator && allowed_control_modes.spectator;
    }
    if (focus.mode == player_game_control_mode::build)
        return allowed_control_modes.spectator && faction;
    return (focus.mode == player_game_control_mode::spectator && allowed_control_modes.spectator) || focus.mode == player_game_control_mode::fixed;
}

inline auto focus_label(gameplay_focus focus) -> std::string {
    switch (focus.mode) {
    case player_game_control_mode::spectator:
        return focus.vessel ? fmt::format("Observe vessel {}", focus.vessel) : "Free spectator";
    case player_game_control_mode::build:
        return focus.vessel ? fmt::format("Build vessel {}", focus.vessel) : "Build a new vessel or building";
    case player_game_control_mode::pilot:
        return fmt::format("Pilot vessel {}", focus.vessel);
    case player_game_control_mode::fixed:
        return "Fixed view";
    case player_game_control_mode::walker:
        return fmt::format("Walk as character {}", focus.character);
    }
    throw std::logic_error("unknown gameplay mode");
}
