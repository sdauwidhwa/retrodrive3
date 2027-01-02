#pragma once
#include "gameplay/catalog_index.hpp"
#include "gameplay/game_data_note.hpp"
#include "pch.hpp"
#include <map>

// See docs/mixtures.md.
enum class mixture_family : uint8_t { watery,
                                      oily,
                                      metal,
                                      slag,
                                      solid,
                                      count };
struct mixture_component_definition {
    std::string    id;                          // "<data patch>:<number>", permanent (docs/game_data.md#record-ids).
    std::string    editor_name;                 // Renamable; never referenced.
    std::string    engine_hardcoded_referenced; // Empty unless engine code names the record by ID; then says where and why (docs/game_data.md#engine-references).
    std::string    name;
    mixture_family family{};
};
constexpr auto game_data_notes(const mixture_component_definition*) {
    return std::array{
        game_data_note{"family", "", "Liquids of one family mix, of different families never do. Solid never melts, such as coal. Smelting keeps metal and leaves slag."},
    };
}
using mixture_component = catalog_index<mixture_component_definition>;
template <>
auto catalog_size<mixture_component_definition>() noexcept -> size_t;
auto mixture_component_of(mixture_component component) -> const mixture_component_definition&;

// A share of a mixture's mass, as records write it.
struct mixture_entry {
    catalog_reference<mixture_component_definition> component;
    float                                           share{};
};
constexpr auto game_data_notes(const mixture_entry*) {
    return std::array{
        game_data_note{"share", "", "Of the mass, above 0 up to 1."},
    };
}
// As instances save it: sorted by component, shares in thousandths adding up to k_mixture_whole.
struct mixture_share {
    mixture_component component;
    uint16_t          share{};
    auto              operator==(const mixture_share&) const -> bool = default;
};
using mixture_composition                        = std::vector<mixture_share>;
inline constexpr uint16_t k_mixture_whole        = 1000;
inline constexpr uint16_t k_mixture_product_step = 10;                                  // Products round to it, so that they stack.
using mixture_masses                             = std::map<mixture_component, double>; // Kilograms.

// Empty for masses that add up to nothing.
auto composition_of(const mixture_masses& masses, uint16_t step) -> mixture_composition;
auto composition_of(std::span<const mixture_entry> entries) -> mixture_composition;
auto valid_composition(const mixture_composition& composition) -> bool;
auto component_share(const mixture_composition& composition, mixture_component component) -> double;
// Adds the mass split by the composition, only its metals with wz_metals_only.
auto add_masses(mixture_masses& masses, const mixture_composition& composition, double mass, bool wz_metals_only) -> void;
// Largest share first, such as "45% white metal, 5% red metal, 50% stone".
auto composition_text(const mixture_composition& composition) -> std::string;

// In hundredths; neutral gives exactly the record's figures and 100 is the best for all three.
inline constexpr uint8_t k_quality_neutral = 50;
struct item_qualities {
    uint8_t power{k_quality_neutral}, durability{k_quality_neutral}, lightness{k_quality_neutral};
    auto    operator==(const item_qualities&) const -> bool = default;
};
// What an item or part instance is made of. An empty composition is its record's.
struct item_material {
    mixture_composition composition;
    item_qualities      qualities;
    auto                operator==(const item_material&) const -> bool = default;
};
auto           valid_item_material(const item_material& material) -> bool;
constexpr auto power_factor(const item_qualities& qualities) -> float { return 0.5f + static_cast<float>(qualities.power) / 100; }
constexpr auto durability_factor(const item_qualities& qualities) -> float { return 0.5f + static_cast<float>(qualities.durability) / 100; }
constexpr auto mass_factor(const item_qualities& qualities) -> float { return 1.25f - static_cast<float>(qualities.lightness) / 200; }

// Which property of its metal an item's power and durability come from.
enum class material_use : uint8_t { none,
                                    blade,
                                    machine,
                                    count };

// From 0 to 1, 0.5 being pure white metal's.
struct alloy_properties {
    float hardness{}, toughness{}, lightness{};
};
constexpr auto game_data_notes(const alloy_properties*) {
    return std::array{
        game_data_note{"hardness",  "", "0 to 1. A blade's power and a machine's durability."},
        game_data_note{"toughness", "", "0 to 1. A machine's power and a blade's durability."},
        game_data_note{"lightness", "", "0 to 1."                                            },
    };
}
struct alloy_rule {
    catalog_reference<mixture_component_definition> component;
    float                                           minimum{}, ideal{}, maximum{};
};
constexpr auto game_data_notes(const alloy_rule*) {
    return std::array{
        game_data_note{"minimum", "", "Share of the metal, 0 to 1."                                       },
        game_data_note{"ideal",   "", "Where the alloy has its own properties; its parent's at the edges."},
        game_data_note{"maximum", "", "Not part of the range unless it is 1."                             },
    };
}
struct alloy_definition;
using alloy_kind = catalog_index<alloy_definition>;
// A node of the identity tree (docs/crafting.md#alloys).
struct alloy_definition {
    std::string                                        id;                          // "<data patch>:<number>", permanent (docs/game_data.md#record-ids).
    std::string                                        editor_name;                 // Renamable; never referenced.
    std::string                                        engine_hardcoded_referenced; // Empty unless engine code names the record by ID; then says where and why (docs/game_data.md#engine-references).
    std::string                                        name;
    std::optional<catalog_reference<alloy_definition>> parent;
    std::vector<alloy_rule>                            rules;
    alloy_properties                                   properties;
};
constexpr auto game_data_notes(const alloy_definition*) {
    return std::array{
        game_data_note{"parent", "", "Exactly one alloy, the root, has none."                             },
        game_data_note{"rules",  "", "All must hold for metal of the parent alloy to be this one instead."},
    };
}
template <>
auto catalog_size<alloy_definition>() noexcept -> size_t;
// References must be resolved. Throws game_data_error.
auto check_alloy_catalog(std::span<const alloy_definition> alloys) -> void;
struct alloy_result {
    alloy_kind       alloy;
    alloy_properties properties;
};
// Judges the metals of the composition alone; nothing when it has none.
auto alloy_of(const mixture_composition& composition) -> std::optional<alloy_result>;
auto alloy_name(alloy_kind alloy) -> std::string_view;
auto qualities_for(const alloy_properties& properties, material_use use) -> item_qualities;
