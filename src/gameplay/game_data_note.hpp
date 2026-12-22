#pragma once
#include <array>
#include <string_view>

// How the game data editor shows a member of a game data type (docs/game_data.md#editor). Types
// list notes with a hook found by ADL next to them:
//   constexpr auto game_data_notes(const T*) -> std::array<game_data_note, N>
// A member without a note is shown by its name alone.
struct game_data_note {
    std::string_view member, unit, description;
};
