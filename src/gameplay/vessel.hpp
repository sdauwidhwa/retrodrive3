#pragma once
#include "gameplay/character_walker.hpp"
#include "gameplay/crafting.hpp"
#include "gameplay/group_sim.hpp"
#include "gameplay/shaft.hpp"
#include "gameplay/structure.hpp"
#include "gameplay/world_engine_settings.hpp"

using vessel_id = uint64_t;

// A vessel body after the first, whose pose maps the layout's as-built coordinates to the world.
struct vessel_body_state {
    glm::dvec3 position{};
    glm::quat  rotation{1, 0, 0, 0};
    glm::vec3  linear_velocity{}, angular_velocity{};
};
// Only parts holding something have an entry.
struct part_inventories {
    structure_part_id               part{};
    std::vector<inventory_instance> inventories;            // One per inventory of the part's gameplay container module.
};
using vessel_contents_list = std::vector<part_inventories>; // Sorted by part.
struct vessel_hinge_state {
    structure_part_id part{};
    float             target{}; // Degrees.
};
// See docs/flight.md#vessel-commands. Every helm on the vessel adds to them.
struct vessel_commands {
    float pitch{}, yaw{}, roll{}; // Momentary, -1..1: positive raises the nose, turns right, rolls right.
    float throttle{}, buoyancy{}; // Maintained, 0..1.
};
// Wire/gameplay values, never Jolt IDs or client render handles. The vessel's own pose and
// velocities are body 0's.
// An excavator with a deposit in reach and room for what it digs.
struct excavator_state {
    structure_part_id part{};
    deposit_id        deposit;
    float             work{}; // Joules toward the next unit.
    auto              operator==(const excavator_state&) const -> bool = default;
};
struct vessel_state {
    vessel_id                                   id{};
    uint64_t                                    faction{}; // Zero for none, as for a felled tree.
    glm::dvec3                                  position{};
    glm::quat                                   rotation{1, 0, 0, 0};
    glm::vec3                                   linear_velocity{}, angular_velocity{};
    uint32_t                                    layout_revision{};
    std::shared_ptr<const structure_layout>     layout; // Resolved from the reliable layout before presentation.
    group_sim_tick_id                           group_sim_tick{};
    group_sim_physics_id                        group_sim_physics{};
    vessel_id                                   carrier{};
    std::vector<vessel_body_state>              bodies;               // Bodies 1 onward of the layout's body map.
    std::vector<vessel_hinge_state>             hinges;               // Each turning hinge's target, by part.
    std::shared_ptr<const structure_layout>     posed;                // The layout as it stands in body 0's frame, made with layout.
    uint32_t                                    inventory_revision{}; // Zero while no part has ever held anything.
    // Resolved from the reliable contents message before presentation.
    std::shared_ptr<const vessel_contents_list> inventories;
    vessel_commands                             commands;
    float                                       gas_temperature{}; // Kelvin, of every lifting gas envelope; 0 until a burner first heats it.
    vessel_shafts                               shafts;
    std::vector<crafting_machine_state>         crafting_machines; // With a recipe chosen, by part.
    std::vector<excavator_state>                excavators;        // Digging, by part.
};
struct vessel_snapshot {
    uint64_t                             tick{};             // Head tick_game.
    std::vector<group_sim_tick_state>    groups_sim_tick;    // Sorted by ID.
    std::vector<group_sim_physics_state> groups_sim_physics; // Sorted by ID.
    std::vector<vessel_state>            vessels;            // Complete membership, sorted by server ID; absence means despawn.
    std::vector<character_walker_state>  character_walkers;  // Same rules as vessels.
};
constexpr auto serial_skip(const vessel_state*) { return std::array<std::string_view, 3>{"layout", "posed", "inventories"}; }
// The part's entry, or null when it holds nothing.
auto           find_part_inventories(const vessel_contents_list& contents, structure_part_id part) -> const part_inventories*;
// Each entry names a part of the layout with a gameplay container module, once, in order.
auto           valid_vessel_contents(const structure_layout& layout, const vessel_contents_list& contents, item_id next_item, std::vector<item_id>& ids) -> bool;
// The layout with each body at its pose relative to body 0; the layout itself for one body.
auto           vessel_posed_layout(const vessel_state& vessel) -> std::shared_ptr<const structure_layout>;
auto           valid_vessel_snapshot(const vessel_snapshot& value) noexcept -> bool;
inline auto    serial_valid(const vessel_snapshot& value) noexcept -> bool { return valid_vessel_snapshot(value); }
auto           interpolate_vessels(const vessel_snapshot& previous, const vessel_snapshot& next, double time, const world_engine_settings& engine) -> std::vector<vessel_state>;
// The world pose of one of a vessel's bodies.
auto           vessel_body_frame(const vessel_state& vessel, uint32_t body) -> std::pair<glm::dvec3, glm::quat>;
// Places carried walkers on their carriers as given in vessels, which callers interpolate first.
auto           interpolate_character_walkers(const vessel_snapshot& previous, const vessel_snapshot& next, double time, std::span<const vessel_state> vessels, const world_engine_settings& engine)
    -> std::vector<character_walker_state>;
