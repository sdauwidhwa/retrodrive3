#pragma once
#include "gameplay/inventory.hpp"
#include "gameplay/tree.hpp"
#include <compare>
#include <glm/ext/quaternion_float.hpp>
#include <glm/ext/vector_double3.hpp>

// See docs/natural_resources.md. Deposits are not terrain: digging never changes them and extracting never
// changes the terrain. Where a deposit lies follows from the seed and the unedited terrain, so it
// never moves; only how much was taken is state.

struct deposit_resource_definition;
using deposit_resource = catalog_index<deposit_resource_definition>;
template <>
auto catalog_size<deposit_resource_definition>() noexcept -> size_t;
// A finite deposit sits half buried at the surface and is emptied by hand. A core is a large body
// buried in rock that a core drill extracts without end.
enum class deposit_class : uint8_t { finite,
                                     core,
                                     count };

inline constexpr double k_deposit_cell_finite = 40.0;
inline constexpr double k_deposit_cell_core   = 1500.0;

// A component's share of a deposit, drawn evenly from the range in steps of k_deposit_grade_step.
struct deposit_component {
    catalog_reference<mixture_component_definition> component;
    float                                           minimum{}, maximum{};
};
constexpr auto game_data_notes(const deposit_component*) {
    return std::array{
        game_data_note{"minimum", "", "Share of the mass, 0 to 1."},
        game_data_note{"maximum", "", "Share of the mass, 0 to 1."},
    };
}
inline constexpr double k_deposit_grade_step = 0.05;

// A finite deposit of this resource holds finite_count_minimum + finite_count_span * size of its
// item, with size uniform in [0, 1).
struct deposit_resource_definition {
    std::string                                                    id;                          // "<data patch>:<number>", permanent (docs/game_data.md#record-ids).
    std::string                                                    editor_name;                 // Renamable; never referenced.
    std::string                                                    engine_hardcoded_referenced; // Empty unless engine code names the record by ID; then says where and why (docs/game_data.md#engine-references).
    std::string                                                    finite_name, core_name;
    catalog_reference<item_definition>                             item;
    uint32_t                                                       finite_count_minimum{}, finite_count_span{};
    std::string                                                    finite_model, core_model;
    float                                                          ease_minimum{1}, ease_maximum{1};
    std::vector<deposit_component>                                 components;
    std::optional<catalog_reference<mixture_component_definition>> remainder;
};
constexpr auto game_data_notes(const deposit_resource_definition*) {
    return std::array{
        game_data_note{"item",         "", "An item ID."                                                                                                   },
        game_data_note{"finite_model", "", "A glTF file in assets/deposits."                                                                               },
        game_data_note{"core_model",   "", "A glTF file in assets/deposits."                                                                               },
        game_data_note{"ease_minimum", "", "Ease of extraction multiplies how fast anything extracts from the deposit."                                    },
        game_data_note{"components",   "", "Each deposit draws its own shares, the first being what it is dug for; empty gives the item's own composition."},
        game_data_note{"remainder",    "", "Makes up the rest of the mass."                                                                                },
    };
}

// One deposit per grid cell at most, so the cell names it.
struct deposit_id {
    deposit_class kind{};
    int64_t       x{}, y{}, z{};
    auto          operator<=>(const deposit_id&) const = default;
};
struct deposit {
    deposit_id       id;
    deposit_resource resource{};
    glm::dvec3       center{};
    glm::quat        rotation{1, 0, 0, 0}; // Local +Y along the surface normal.
    float            radius{};             // Of the drawn body, metres.
    item_stack       content;              // At creation. A core's count is zero: it never runs out.
    float            ease{1};
};

[[nodiscard]] auto deposit_cell_size(deposit_class kind) noexcept -> double;
[[nodiscard]] auto deposit_at(uint64_t seed, deposit_id id) -> std::optional<deposit>;
// Every cell whose box comes within radius of position, nearest first.
[[nodiscard]] auto deposit_cells_near(glm::dvec3 position, double radius, deposit_class kind) -> std::vector<deposit_id>;
[[nodiscard]] auto deposit_resource_of(deposit_resource resource) -> const deposit_resource_definition&;
[[nodiscard]] auto deposit_name(const deposit& value) -> std::string_view;
[[nodiscard]] auto deposit_unit(const deposit& value) -> item_stack;
// Such as "45% white metal, 5% red metal, 50% stone · 1.40× output"; empty for resources without grades.
[[nodiscard]] auto deposit_grade_text(const deposit& value) -> std::string;
struct held_item;
// What a character works the resource with: the item in its main hand, or its bare hands while both
// hands are free; null if that does not work on it (docs/natural_resources.md#extraction).
[[nodiscard]] auto held_extractor(const std::vector<inventory_instance>& inventories, uint64_t character, const std::optional<held_item>& main_hand, deposit_resource resource) -> const hand_extractor_module*;
// The axe in the main hand, unless the hands are busy.
[[nodiscard]] auto held_chopper(const std::vector<inventory_instance>& inventories, uint64_t character, const std::optional<held_item>& main_hand) -> const chopping_module*;
// The hammer in the main hand, unless the hands are busy.
[[nodiscard]] auto held_repairer(const std::vector<inventory_instance>& inventories, uint64_t character, const std::optional<held_item>& main_hand) -> const repairing_module*;
inline auto        serial_valid(const deposit_id& id) noexcept -> bool {
    return std::to_underlying(id.kind) < std::to_underlying(deposit_class::count);
}

// Taken units of a finite deposit, by the authority. revision orders changes for replicas.
struct deposit_state {
    deposit_id id;
    uint32_t   taken{};
    uint64_t   revision{};
};
// A part of a vessel an axe cuts.
struct chopped_part {
    uint64_t vessel{};
    uint32_t part{};
    auto     operator<=>(const chopped_part&) const = default;
};
// A damaged part of a vessel a hammer repairs.
struct repaired_part {
    uint64_t vessel{};
    uint32_t part{};
    auto     operator<=>(const repaired_part&) const = default;
};
// What a character works on until stopped: a finite deposit it extracts, a tree it snaps off or
// fells, a part it cuts or a part it repairs.
using extract_target = std::variant<deposit_id, tree_id, chopped_part, repaired_part>;
inline auto serial_valid(const extract_target& target) noexcept -> bool {
    return !std::holds_alternative<deposit_id>(target) || std::get<deposit_id>(target).kind == deposit_class::finite;
}

inline auto serial_valid(const deposit_state& state) noexcept -> bool { return serial_valid(state.id) && state.id.kind == deposit_class::finite && state.revision; }
