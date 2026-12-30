#pragma once
#include "gameplay/deposit.hpp"
#include "gameplay/group_sim.hpp"
#include "gameplay/inventory.hpp"
#include <glm/ext/quaternion_float.hpp>
#include <glm/ext/vector_float3.hpp>

using character_walker_id = uint64_t;

inline constexpr float k_character_walker_radius        = 0.35f;
inline constexpr float k_character_walker_cylinder_half = 0.55f; // Total height 1.8 m.
inline constexpr float k_character_walker_eye_height    = 0.65f; // Above the capsule centre.

enum class hand_side : uint8_t { main,
                                 off,
                                 count };
// An item in hand stays in its quick inventory (docs/inventory.md#holding); this names it there. A
// two-handed item is held in the main hand.
struct held_item {
    inventory_address inventory;
    item_kind         kind{};
    auto              operator==(const held_item&) const -> bool = default;
};
// The stack a hand holds: null for an empty hand, or one whose item is no longer a quick item.
auto held_stack(const std::vector<inventory_instance>& inventories, character_walker_id id, const std::optional<held_item>& held) -> const item_stack*;
// Two-handed items count as held in the main hand.
auto wz_grip_allows(item_grip grip, hand_side hand) -> bool;
// Something bulky in the character's own inventories takes both hands.
auto wz_hands_busy(const std::vector<inventory_instance>& inventories) -> bool;
// Neither carrying something bulky nor holding anything in the main hand.
auto wz_bare_hands(const std::vector<inventory_instance>& inventories, character_walker_id id, const std::optional<held_item>& main_hand) -> bool;

// Wire view. A carried walker's pose is relative to its carrier body's frame, so clients compose it
// with the body's interpolated pose instead of interpolating two fast objects.
struct character_walker_state {
    character_walker_id                                    id{};
    uint64_t                                               faction{};
    uint64_t                                               player{};       // The player playing it; 0 for a faction character.
    uint64_t                                               carrier{};      // Vessel ID, 0 when free.
    uint32_t                                               carrier_body{}; // Of the carrier vessel's bodies.
    glm::dvec3                                             position{};
    glm::vec3                                              linear_velocity{};
    glm::vec3                                              carrier_position{};
    glm::quat                                              reference{1, 0, 0, 0}; // World rotation of the frame look and stance refer to.
    glm::quat                                              look{1, 0, 0, 0};
    glm::quat                                              stance{1, 0, 0, 0};    // The body; see stance_from_look.
    glm::vec3                                              gravity{};             // Felt, in the reference frame.
    uint32_t                                               reference_epoch{};     // Changes when look is re-expressed in a new frame.
    bool                                                   grounded{};
    group_sim_tick_id                                      group_sim_tick{};
    group_sim_physics_id                                   group_sim_physics{};
    uint32_t                                               inventory_revision{};
    uint64_t                                               seat_vessel{}; // The seat the character is on, if any.
    uint32_t                                               seat_part{};
    uint16_t                                               seat_index{};
    std::optional<held_item>                               held_main_hand, held_off_hand;
    std::optional<extract_target>                          extract;            // What it gathers from until stopped.
    float                                                  extract_fraction{}; // Of the unit or stroke under way.
    std::vector<character_action_state_entry>              action_states;
    // Resolved from the reliable inventory message before presentation.
    std::shared_ptr<const std::vector<inventory_instance>> inventories;
};
constexpr auto serial_skip(const character_walker_state*) { return std::array<std::string_view, 1>{"inventories"}; }
