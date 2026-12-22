#include "gameplay/world_engine_settings.hpp"
#include <cmath>

auto world_engine_settings_problem(const world_engine_settings& settings) -> std::string_view {
    if (settings.tick_game_per_second < k_tick_game_per_second_minimum || settings.tick_game_per_second > k_tick_game_per_second_maximum)
        return "The tick rate must be 30 to 240 per second.";
    if (settings.tick_game_grouping == 0)
        return "Grouping must run at least once every tick.";
    if (!(settings.group_sim_merge_margin > 0) || !std::isfinite(settings.group_sim_merge_margin) || !std::isfinite(settings.group_sim_split_margin))
        return "The merge margin must be a positive number of metres.";
    if (!(settings.group_sim_split_margin > settings.group_sim_merge_margin))
        return "The split margin must be larger than the merge margin.";
    return {};
}
