#pragma once
#include <cstdint>
#include <string_view>

// Engine settings of one world. The tick rate is fixed when the world is created; the rest may
// change whenever it is loaded. A count limit only refuses creating more, so lowering one keeps
// what the world already has.
struct world_engine_settings {
    uint32_t tick_game_per_second{60};
    uint32_t vessels{4096}, character_walkers{64}, cargo_crates{64};
    uint32_t parts_per_vessel{64}, connections_per_vessel{256};
    // Groups are checked for merging every tick and split every tick_game_grouping. Two actors share
    // a group when the gap between their bounding spheres is under a margin, in metres, plus what
    // their relative speed covers twice over the horizon: one tick for merging, a grouping period
    // for splitting, so a split pair cannot merge again within a period.
    uint32_t tick_game_grouping{20};
    double   group_sim_merge_margin{4}, group_sim_split_margin{32};

    auto tick_seconds() const -> float { return 1.0f / static_cast<float>(tick_game_per_second); }
    auto ticks_to_seconds(uint64_t tick) const -> double { return static_cast<double>(tick) / tick_game_per_second; }
    auto seconds_to_ticks(double seconds) const -> uint64_t { return seconds > 0 ? static_cast<uint64_t>(seconds * tick_game_per_second + 0.5) : 0; }
};
inline constexpr uint32_t k_tick_game_per_second_minimum = 30, k_tick_game_per_second_maximum = 240;
// Empty when the settings can run.
auto                      world_engine_settings_problem(const world_engine_settings& settings) -> std::string_view;
