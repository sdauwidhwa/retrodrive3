#pragma once
#include <cstdint>

// How dropped items lie in the world (docs/inventory.md#loose-items): gathered into a pile within
// reach, one loose object per dropped stack, or one per item.
enum class loose_item_grouping : uint8_t { pile,
                                           stack,
                                           item,
                                           count };

// Gameplay rules of one world, which may change whenever it is loaded.
struct world_game_rules {
    bool                wz_player_versus_player{};            // Player factions may be hostile to each other.
    uint32_t            limit_count_player_character_base{3}; // Player characters each player may have.
    bool                wz_free_construction{};               // Building takes no materials (docs/construction.md#building-from-materials).
    loose_item_grouping loose_items{};
};
