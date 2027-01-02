#pragma once
#include "gameplay/catalog_index.hpp"
#include "gameplay/character_action_state.hpp"
#include "gameplay/game_data_note.hpp"
#include "gameplay/mixture.hpp"
#include "pch.hpp"
#include <variant>

// See docs/inventory.md. Volumes are cubic metres, masses kilograms.
using item_id = uint64_t;

struct item_definition;
using item_kind = catalog_index<item_definition>;
template <>
auto catalog_size<item_definition>() noexcept -> size_t;
struct actor_definition;
template <>
auto catalog_size<actor_definition>() noexcept -> size_t;
struct deposit_resource_definition;
template <>
auto catalog_size<deposit_resource_definition>() noexcept -> size_t;
// Bulky items are carried in both hands (docs/inventory.md#holding); held items can be taken in hand.
enum class item_category : uint8_t { general,
                                     back,
                                     torso,
                                     waist,
                                     attachment,
                                     bulky,
                                     held,
                                     count };
using item_category_set = uint8_t;
constexpr auto                     item_category_bit(item_category category) -> item_category_set { return static_cast<item_category_set>(1u << std::to_underlying(category)); }
inline constexpr item_category_set k_item_categories_all = (1u << std::to_underlying(item_category::count)) - 1;

inline constexpr uint32_t k_item_stack_limit       = 1'000'000;
inline constexpr size_t   k_inventory_depth_limit  = 8;
inline constexpr size_t   k_inventory_stacks_limit = 4096; // Per actor, nested stacks included.

struct inventory_definition {
    std::string       name;
    double            capacity_volume{};
    uint32_t          item_limit{};
    item_category_set categories{k_item_categories_all};
    bool              wz_worn{};
    double            length_limit{};
    bool              wz_quick{};
};
constexpr auto game_data_notes(const inventory_definition*) {
    return std::array{
        game_data_note{"capacity_volume", "m³", ""                                                                                                                              },
        game_data_note{"item_limit",      "",   "Zero means unlimited."                                                                                                         },
        game_data_note{"categories",      "",   "The item categories it admits, as bits: 1 general, 2 back, 4 torso, 8 waist, 16 attachment, 32 bulky, 64 held."                },
        game_data_note{"wz_worn",         "",   "Hangs outside its container: no volume limit."                                                                                 },
        game_data_note{"length_limit",    "m",  "The longest held item it admits; zero means any."                                                                              },
        game_data_note{"wz_quick",        "",   "Reached without opening anything: held items in it can be taken in hand, as can those in quick inventories of the items in it."},
    };
}
struct hand_extractor_module {
    double                                                      reach{};
    float                                                       seconds_per_unit{};
    std::vector<catalog_reference<deposit_resource_definition>> resources;
};
constexpr auto game_data_notes(const hand_extractor_module*) {
    return std::array{
        game_data_note{"reach",            "m", "From the character's centre to a deposit's surface."},
        game_data_note{"seconds_per_unit", "s", ""                                                   },
        game_data_note{"resources",        "",  "The deposit resources it works on."                 }
    };
}
constexpr auto serial_tag(const hand_extractor_module*) -> std::string_view { return "hand_extractor"; }
struct crafting_environment_definition;
template <>
auto catalog_size<crafting_environment_definition>() noexcept -> size_t;
// Provides a crafting environment (docs/crafting.md): held by the character for an item, within
// reach for a part.
struct crafting_environment_module {
    catalog_reference<crafting_environment_definition> environment;
};
constexpr auto serial_tag(const crafting_environment_module*) -> std::string_view { return "crafting_environment"; }
enum class item_grip : uint8_t { one_hand,
                                 two_hands,
                                 main_hand,
                                 off_hand,
                                 count };
// Required by, and only on, items of the held category.
struct holdable_module {
    item_grip grip{};
    double    length{};
};
constexpr auto game_data_notes(const holdable_module*) {
    return std::array{
        game_data_note{"grip",   "",  "One hand (either), two hands, main hand only (firearms) or off hand only (shields)."},
        game_data_note{"length", "m", "Holsters and pockets admit it up to their length limit."                            }
    };
}
constexpr auto serial_tag(const holdable_module*) -> std::string_view { return "holdable"; }
// An axe: each stroke in the main hand does work on a choppable part within reach
// (docs/natural_resources.md#felling-and-cutting-up).
struct chopping_module {
    double reach{};
    float  seconds_per_stroke{};
    float  work_per_stroke{};
};
constexpr auto game_data_notes(const chopping_module*) {
    return std::array{
        game_data_note{"reach",              "m", "From the character's centre to the part."},
        game_data_note{"seconds_per_stroke", "s", ""                                        },
        game_data_note{"work_per_stroke",    "",  "Against a part's work_per_cubic_metre."  },
    };
}
constexpr auto serial_tag(const chopping_module*) -> std::string_view { return "chopping"; }
// A hammer: each stroke in the main hand takes damage off a damaged part within reach
// (docs/roadmap.md#damage).
struct repairing_module {
    double reach{};
    float  seconds_per_stroke{};
    float  repair_per_stroke{};
};
constexpr auto game_data_notes(const repairing_module*) {
    return std::array{
        game_data_note{"reach",              "m", "From the character's centre to the part."        },
        game_data_note{"seconds_per_stroke", "s", ""                                                },
        game_data_note{"repair_per_stroke",  "",  "Damage taken off, of the 1 that destroys a part."},
    };
}
constexpr auto serial_tag(const repairing_module*) -> std::string_view { return "repairing"; }
using item_module = std::variant<hand_extractor_module, crafting_environment_module, holdable_module, chopping_module, repairing_module>;

// A flexible container (volume_folded < volume_full) is folded while empty and full otherwise.
struct item_definition {
    std::string                       id;                          // "<data patch>:<number>", permanent (docs/game_data.md#record-ids).
    std::string                       editor_name;                 // Renamable; never referenced.
    std::string                       engine_hardcoded_referenced; // Empty unless engine code names the record by ID; then says where and why (docs/game_data.md#engine-references).
    std::string                       name;
    item_category                     category{};
    float                             mass{};
    double                            volume_folded{}, volume_full{};
    std::vector<inventory_definition> inventories;
    std::vector<item_module>          modules;
    std::vector<mixture_entry>        composition;
    material_use                      use{};
};
constexpr auto game_data_notes(const item_definition*) {
    return std::array{
        game_data_note{"mass",          "kg", ""                                                                                                },
        game_data_note{"volume_folded", "m³", ""                                                                                                },
        game_data_note{"volume_full",   "m³", ""                                                                                                },
        game_data_note{"composition",   "",   "What an instance that says nothing else is made of; shares add up to 1, or none."                },
        game_data_note{"use",           "",   "Blades and machines made of metal get qualities from it; none is a material or has no qualities."}
    };
}
template <class Module>
auto find_module(const item_definition& definition) -> const Module* {
    for (const auto& module : definition.modules)
        if (const auto* p_module = std::get_if<Module>(&module))
            return p_module;
    return nullptr;
}
auto compile_item_definition(const item_definition& definition) -> void;
// path prefixes the field names in errors.
auto compile_hand_extractor_module(const hand_extractor_module& module, std::string_view path) -> void;
auto item_definition_of(item_kind kind) -> const item_definition&;

// How a character moves and how far it reaches.
struct character_walker_capabilities {
    float                                                walk_speed{}, walk_acceleration{}, jump_speed{};
    float                                                thrust_force{};
    float                                                seat_reach{};
    float                                                inventory_reach{};
    float                                                build_reach{};
    catalog_reference<character_action_state_definition> action_state_root;
    hand_extractor_module                                bare_hands;
};
constexpr auto game_data_notes(const character_walker_capabilities*) {
    return std::array{
        game_data_note{"walk_speed",        "m/s",  ""                                                                                   },
        game_data_note{"walk_acceleration", "m/s²", ""                                                                                   },
        game_data_note{"jump_speed",        "m/s",  ""                                                                                   },
        game_data_note{"thrust_force",      "N",    "EVA backpack."                                                                      },
        game_data_note{"seat_reach",        "m",    "Capsule centre to seat handle."                                                     },
        game_data_note{"inventory_reach",   "m",    "Between the character's centre and a container's."                                  },
        game_data_note{"build_reach",       "m",    "Between the character's centre and a part it builds."                               },
        game_data_note{"action_state_root", "",     "The root of the character's action states (docs/character_action_state_machine.md)."},
        game_data_note{"bare_hands",        "",     "What the character takes from deposits holding no tool for them."                   },
    };
}
// An actor type that is a container, such as a character.
struct actor_definition {
    std::string                                  id;                          // "<data patch>:<number>", permanent (docs/game_data.md#record-ids).
    std::string                                  editor_name;                 // Renamable; never referenced.
    std::string                                  engine_hardcoded_referenced; // Empty unless engine code names the record by ID; then says where and why (docs/game_data.md#engine-references).
    float                                        mass{};
    std::vector<inventory_definition>            inventories;
    std::optional<character_walker_capabilities> walker;
};
constexpr auto game_data_notes(const actor_definition*) {
    return std::array{
        game_data_note{"mass",   "kg", "Without what it carries."},
        game_data_note{"walker", "",   "Characters only."        }
    };
}

// Stacks merge only when their traits are equal. Expiry is not simulated yet.
struct item_traits {
    std::optional<uint64_t> tick_expiry;
    item_material           material;
    auto                    operator==(const item_traits&) const -> bool = default;
};
struct inventory_instance;
// A container item is always a stack of one with its own ID and one instance per definition inventory.
struct item_stack {
    item_kind                       kind{};
    uint32_t                        count{1};
    item_id                         id{};
    item_traits                     traits;
    std::vector<inventory_instance> inventories;
};
struct inventory_instance {
    std::vector<item_stack> content;
};

enum class container_kind : uint8_t { character_walker,
                                      item,
                                      vessel_part,
                                      count };
auto actor_definition_of(container_kind kind) -> const actor_definition&;
auto character_walker_capabilities_of() -> const character_walker_capabilities&;
struct container_ref {
    container_kind kind{};
    uint64_t       id{};   // A vessel part's vessel.
    uint32_t       part{}; // A vessel part's structure_part_id; zero for the other kinds.
    auto           operator==(const container_ref&) const -> bool = default;
    auto           operator<=>(const container_ref&) const        = default;
};
struct inventory_address {
    container_ref container;
    uint8_t       index{};
    auto          operator==(const inventory_address&) const -> bool = default;
};

// Inventories of the actors that are containers.
auto inventory_definitions_of(container_kind kind) -> std::span<const inventory_definition>;
auto wz_container(item_kind kind) -> bool;
auto wz_flexible(item_kind kind) -> bool;
auto new_item_stack(item_kind kind, uint32_t count, item_id id = 0) -> item_stack;

// Its own composition, else its record's.
auto item_composition(const item_stack& stack) -> mixture_composition;
auto wz_empty(const item_stack& stack) -> bool;
auto item_volume(const item_stack& stack) -> double;
auto item_mass(const item_stack& stack) -> double;
auto inventory_volume(const inventory_instance& inventory) -> double;
auto inventory_mass(const inventory_instance& inventory) -> double;
auto inventories_mass(std::span<const inventory_instance> inventories) -> double;
auto inventory_item_count(const inventory_instance& inventory) -> uint64_t;

enum class inventory_verdict : uint8_t { admitted,
                                         refused,
                                         full };
auto                    inventory_admits(const inventory_definition& definition, const inventory_instance& inventory, const item_stack& stack) -> inventory_verdict;
// Merges a plain stack into the first equal one, otherwise appends.
auto                    inventory_insert(inventory_instance& inventory, item_stack stack) -> void;
// Puts a plain stack, or a container item that has its ID, into the first inventory that admits it:
// the container's own in order, then those of the container items inside, depth first. Packed
// containers are skipped.
auto                    inventory_deliver(std::span<const inventory_definition> owners, std::vector<inventory_instance>& inventories, const item_stack& stack) -> bool;
// Takes up to count items of a kind that are not container items, depth first: each inventory's
// stacks in order, a container item's inventories at its place. Returns how many it took.
// What it took is added to p_taken.
auto                    inventory_take(std::vector<inventory_instance>& inventories, item_kind kind, uint32_t count, std::vector<item_stack>* p_taken = nullptr) -> uint32_t;
// Takes items of the kind in the same order until they hold the mass of the component, never
// splitting one; items without any of it are left. Returns the mass taken.
auto                    inventory_take_component(std::vector<inventory_instance>& inventories, item_kind kind, mixture_component component, double mass, std::vector<item_stack>& taken) -> double;
auto                    inventory_component_mass(const std::vector<inventory_instance>& inventories, item_kind kind, mixture_component component) -> double;
inline constexpr double k_component_mass_tolerance = 1e-6; // Kilograms.
// Whether a stack of the kind lies anywhere in the inventories, container items included.
auto                    inventory_holds_kind(const std::vector<inventory_instance>& inventories, item_kind kind) -> bool;
// Takes out the first container item of the kind, depth first, with what it holds.
auto                    inventory_take_container(std::vector<inventory_instance>& inventories, item_kind kind) -> std::optional<item_stack>;
// Admission by the inventory's length limit alone.
auto                    wz_within_length_limit(const inventory_definition& definition, item_kind kind) -> bool;
struct quick_item {
    inventory_address inventory;
    const item_stack* p_stack{};
};
// Held items reached through quick inventories alone, depth first (docs/inventory.md#holding).
auto quick_items(std::span<const inventory_definition> owners, const std::vector<inventory_instance>& inventories, container_ref owner) -> std::vector<quick_item>;
// How many inventory_take could take.
auto inventory_loose_count(const std::vector<inventory_instance>& inventories, item_kind kind) -> uint64_t;
// The first module of the given type on any item in the inventories, depth first.
template <class Module>
auto held_module(const std::vector<inventory_instance>& inventories) -> const Module* {
    for (const auto& inventory : inventories)
        for (const auto& stack : inventory.content) {
            if (const auto* p_module = find_module<Module>(item_definition_of(stack.kind)))
                return p_module;
            if (const auto* p_module = held_module<Module>(stack.inventories))
                return p_module;
        }
    return nullptr;
}

struct inventory_location {
    inventory_instance*         p_inventory{};
    const inventory_definition* p_definition{};
    item_stack*                 p_owner{};          // The container item holding the inventory; null for an actor.
    bool                        wz_owner_counted{}; // The owner lies in an inventory that limits volume.
    std::vector<item_id>        v_lineage;          // Container items from the actor down to the owner.
};
// Finds an inventory of a container, whose inventories are given with their definitions, or of a
// container item nested anywhere inside them.
auto locate_inventory(std::vector<inventory_instance>& inventories, std::span<const inventory_definition> owners, container_ref container, const inventory_address& address) -> std::optional<inventory_location>;
auto wz_holds_item(const std::vector<inventory_instance>& inventories, item_id id) -> bool;
// Checks shapes, identities, categories, limits and capacities. Adds the container item IDs to ids.
auto valid_inventories(std::span<const inventory_definition> owners, const std::vector<inventory_instance>& inventories, item_id next_item, std::vector<item_id>& ids) -> bool;
