#pragma once

#include "gameplay/crafting.hpp"
#include "gameplay/deposit.hpp"
#include "gameplay/faction.hpp"
#include "gameplay/terrain.hpp"
#include "gameplay/tree.hpp"
#include "gameplay/vessel.hpp"
#include <variant>

// Network-visible identities are allocated by the server. Request sequences belong to a client
// connection and prevent duplicate/reordered execution; they are not object or command identities.
using server_command_id = uint64_t;

struct terraform_command {
    glm::dvec3                          center{0};
    double                              radius{};
    terrain_system::terraform_operation operation{terrain_system::terraform_operation::add_solid};
    uint8_t                             material{};
};
struct extract_terrain_command {
    glm::dvec3 center{0};
    double     radius{};
    uint32_t   samples_per_axis{24};
};
// The part's kind, parameters and rigidity start the vessel, with its origin at position.
struct spawn_vessel_command {
    glm::dvec3     position{};
    glm::quat      rotation{1, 0, 0, 0};
    structure_part part;
};
struct despawn_vessel_command {
    vessel_id vessel{};
};
struct spawn_character_walker_command {
    glm::dvec3 position{};
};
struct despawn_character_walker_command {
    character_walker_id character{};
};
// Moves count items of the source stack. kind must match the stack, so a stale index fails safely.
struct move_item_command {
    character_walker_id character{};
    inventory_address   source;
    uint32_t            stack{};
    item_kind           kind{};
    uint32_t            count{};
    inventory_address   destination;
};
// Runs a recipe once (docs/crafting.md): inputs from the character's inventories, then storage
// within reach; outputs to the same places. All or nothing.
struct craft_recipe_command {
    character_walker_id character{};
    recipe_kind         recipe{};
};
// Chooses what a crafting machine within the character's reach makes, or nothing. Choosing another
// recipe loses the work done.
struct set_machine_recipe_command {
    character_walker_id        character{};
    vessel_id                  vessel{};
    structure_part_id          part{};
    std::optional<recipe_kind> recipe;
};
// Drops count items of the source stack in front of the character, lying as the world's rules
// group them; an assembled part's item lies as that part, loose (docs/inventory.md#loose-items).
// A speed throws them along the character's look, on top of its own velocity.
struct drop_item_command {
    character_walker_id character{};
    inventory_address   source;
    uint32_t            stack{};
    item_kind           kind{};
    uint32_t            count{};
    float               speed{};
};
inline constexpr float k_throw_speed_limit = 6; // Metres per second.
// Into the character's inventories: a loose part as its item, or as much of a loose items vessel's
// contents as fits.
struct pick_up_command {
    character_walker_id character{};
    vessel_id           vessel{};
};
// Takes a quick item in hand, or empties the hand without one (docs/inventory.md#holding).
struct hold_item_command {
    character_walker_id      character{};
    hand_side                hand{};
    std::optional<held_item> item;
};
// A spectator tool. Container items are created one at a time.
struct spawn_item_command {
    inventory_address destination;
    item_kind         kind{};
    uint32_t          count{1};
};
// move is in the walker's heading frame: x right, y up (jump or thrust), z forward, each -1..1.
// look is absolute in the frame named by reference_epoch; a stale epoch keeps the old look.
// Moving stops gathering.
struct control_character_walker_command {
    character_walker_id character{};
    glm::vec3           move{};
    glm::quat           look{1, 0, 0, 0};
    uint32_t            reference_epoch{};
    seat_input_values   seat_inputs;
};
// The character gathers from the target until stopped, by an empty target, moving or a seat, or
// until nothing more comes of it (docs/natural_resources.md#extraction).
struct gather_command {
    character_walker_id           character{};
    std::optional<extract_target> target;
};
struct weld_part_command {
    vessel_id      vessel{};
    uint32_t       revision{};
    structure_part part; // The authority assigns the new ID.
};
struct remove_part_command {
    vessel_id         vessel{};
    uint32_t          revision{};
    structure_part_id part{};
};
// Welds a loose one-part vessel into the vessel, at a pose in the vessel's body 0 frame close to
// where it is; what it stores comes along (docs/furniture.md).
struct attach_part_command {
    vessel_id vessel{};
    uint32_t  revision{};
    vessel_id loose{};
    glm::vec3 position{};
    glm::quat rotation{1, 0, 0, 0};
};
// Splits a part off where it stands as a one-part vessel with what it stores, unless that would cut
// the vessel in two.
struct detach_part_command {
    vessel_id         vessel{};
    uint32_t          revision{};
    structure_part_id part{};
};
// Lays a pipe or cable between two free sockets of one kind (docs/pipes_and_cables.md).
struct connect_sockets_command {
    vessel_id            vessel{};
    uint32_t             revision{};
    structure_connection connection;
};
// Removes the connection holding the socket.
struct disconnect_socket_command {
    vessel_id        vessel{};
    uint32_t         revision{};
    structure_socket socket;
};
// A character gets on one of a part's seats, or off with a zero vessel.
struct take_seat_command {
    character_walker_id character{};
    vessel_id           vessel{};
    structure_part_id   part{};
    uint16_t            seat_index{};
};
// Faction membership (docs/roadmap.md#factions). A member invites another player, who accepts to
// join; leaving founds a new faction of one.
struct invite_to_faction_command {
    player_id player{};
};
struct accept_faction_invitation_command {
    faction_id faction{};
};
struct leave_faction_command {};
// The sender's faction's stance toward another faction.
struct set_faction_stance_command {
    faction_id     faction{};
    faction_stance stance{};
};
using game_command = std::variant<terraform_command, extract_terrain_command, spawn_vessel_command, despawn_vessel_command, weld_part_command, remove_part_command, spawn_character_walker_command, despawn_character_walker_command, control_character_walker_command, move_item_command, spawn_item_command, take_seat_command, connect_sockets_command, disconnect_socket_command, invite_to_faction_command, accept_faction_invitation_command, leave_faction_command, set_faction_stance_command, attach_part_command, detach_part_command, craft_recipe_command, drop_item_command, pick_up_command, hold_item_command, gather_command, set_machine_recipe_command>;
inline auto is_faction_command(const game_command& c) -> bool {
    return std::holds_alternative<invite_to_faction_command>(c) || std::holds_alternative<accept_faction_invitation_command>(c) || std::holds_alternative<leave_faction_command>(c) || std::holds_alternative<set_faction_stance_command>(c);
}
inline auto is_terrain_command(const game_command& c) -> bool {
    return std::holds_alternative<terraform_command>(c) || std::holds_alternative<extract_terrain_command>(c);
}
struct command_request {
    uint64_t     sequence{};
    game_command payload;
};
enum class command_status { queued,
                            applied,
                            unknown_player,
                            invalid_sequence,
                            invalid_payload,
                            queue_full,
                            session_closed,
                            unknown_vessel,
                            not_owner,
                            vessel_limit,
                            piloting_disabled,
                            debug_free_camera_required,
                            stale_layout,
                            invalid_weld,
                            occupied_space,
                            part_required,
                            unknown_character,
                            character_limit,
                            unknown_container,
                            out_of_reach,
                            item_refused,
                            container_full,
                            container_packed,
                            stale_inventory,
                            no_seat,
                            seat_taken,
                            invalid_connection,
                            unknown_connection,
                            player_character_limit,
                            unknown_faction,
                            no_invitation,
                            player_versus_player_disabled,
                            hinge_turned,
                            foundation_off_ground,
                            storage_not_empty,
                            not_loose,
                            already_loose,
                            missing_materials,
                            no_crafting_environment,
                            no_builder_in_reach,
                            no_construction_recipe,
                            built_in_place_only,
                            not_storable,
                            not_buildable,
                            hands_busy,
                            wrong_hand,
                            not_holdable,
                            count };
struct command_receipt {
    command_status    status;
    server_command_id id{};
};
struct command_result {
    server_command_id                                        id;
    player_id                                                player;
    uint64_t                                                 request_sequence;
    uint64_t                                                 tick;
    command_status                                           status;
    terrain_system::terrain_edit_id                          edit{};
    std::optional<terrain_system::terrain_extraction_result> extraction;
    vessel_id                                                vessel{};
    character_walker_id                                      character{};
};
