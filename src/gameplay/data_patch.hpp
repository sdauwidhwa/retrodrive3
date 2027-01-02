#pragma once
#include "gameplay/game_content.hpp"
#include "gameplay/game_data_error.hpp"
#include "utils/serial/json.hpp"
#include <array>

// Data patches on disk (docs/game_data.md#data-patches-and-overrides). A data patch is a directory
// named by its ID, holding manifest.json and one JSON array of entries per catalog. An entry whose
// ID names the patch defines a record with every member. Any other entry overrides the record of a
// dependency with only the members it changes; lists are written whole and keep their length.
//
// Record IDs (docs/game_data.md#record-ids). In memory, in merged game data and on the wire a
// record ID is "<data patch>:<number>". In the files, the patch's own records are bare numbers and
// a dependency's records are "<alias>:<number>", the alias mapped to the dependency by the
// manifest, so renaming a data patch rewrites only manifests. A reference left empty is null.

enum class game_data_catalog : uint8_t { parts,
                                         connection_kinds,
                                         items,
                                         actors,
                                         deposit_resources,
                                         biomes,
                                         tree_species,
                                         character_action_states,
                                         seat_kinds,
                                         crafting_environments,
                                         recipes,
                                         mixture_components,
                                         alloys,
                                         count };
inline constexpr size_t k_game_data_catalog_count = std::to_underlying(game_data_catalog::count);

// Every load order starts with it.
inline constexpr std::string_view k_root_data_patch          = "vanilla_000";
inline constexpr std::string_view k_data_patch_manifest_file = "manifest.json";

struct data_patch_manifest {
    std::string                        display_name;
    // Alias to data patch ID: the only data patches whose records this one may reference or
    // override. Each must load before it.
    std::map<std::string, std::string> dependencies;
    // Numbers are never reused, so a removed record's number cannot come to mean another record.
    uint32_t                           next_record_number{1};
};
struct data_patch_entry {
    std::string id;
    std::string json; // Compact, with record IDs in memory form.
    auto        operator==(const data_patch_entry&) const -> bool = default;
};
struct data_patch {
    std::string                                                          id;
    data_patch_manifest                                                  manifest;
    std::array<std::vector<data_patch_entry>, k_game_data_catalog_count> catalogs;
    std::filesystem::path                                                directory; // Empty until first written.
};
// A server sends its data patches to joining peers without its directories.
constexpr auto serial_skip(const data_patch*) { return std::array<std::string_view, 1>{"directory"}; }
auto           serial_valid(const data_patch& value) -> bool;

template <class F>
auto with_catalog_record(game_data_catalog catalog, F&& f) -> decltype(auto) {
    switch (catalog) {
    case game_data_catalog::parts:
        return f(std::type_identity<structure_part_definition>{});
    case game_data_catalog::connection_kinds:
        return f(std::type_identity<connection_kind_definition>{});
    case game_data_catalog::items:
        return f(std::type_identity<item_definition>{});
    case game_data_catalog::actors:
        return f(std::type_identity<actor_definition>{});
    case game_data_catalog::deposit_resources:
        return f(std::type_identity<deposit_resource_definition>{});
    case game_data_catalog::biomes:
        return f(std::type_identity<biome_definition>{});
    case game_data_catalog::tree_species:
        return f(std::type_identity<tree_species_definition>{});
    case game_data_catalog::character_action_states:
        return f(std::type_identity<character_action_state_definition>{});
    case game_data_catalog::seat_kinds:
        return f(std::type_identity<seat_kind_definition>{});
    case game_data_catalog::crafting_environments:
        return f(std::type_identity<crafting_environment_definition>{});
    case game_data_catalog::recipes:
        return f(std::type_identity<recipe_definition>{});
    case game_data_catalog::mixture_components:
        return f(std::type_identity<mixture_component_definition>{});
    default:
        return f(std::type_identity<alloy_definition>{});
    }
}
template <class Record>
constexpr auto catalog_of_record() -> game_data_catalog {
    if constexpr (std::is_same_v<Record, structure_part_definition>)
        return game_data_catalog::parts;
    else if constexpr (std::is_same_v<Record, connection_kind_definition>)
        return game_data_catalog::connection_kinds;
    else if constexpr (std::is_same_v<Record, item_definition>)
        return game_data_catalog::items;
    else if constexpr (std::is_same_v<Record, actor_definition>)
        return game_data_catalog::actors;
    else if constexpr (std::is_same_v<Record, deposit_resource_definition>)
        return game_data_catalog::deposit_resources;
    else if constexpr (std::is_same_v<Record, biome_definition>)
        return game_data_catalog::biomes;
    else if constexpr (std::is_same_v<Record, tree_species_definition>)
        return game_data_catalog::tree_species;
    else if constexpr (std::is_same_v<Record, character_action_state_definition>)
        return game_data_catalog::character_action_states;
    else if constexpr (std::is_same_v<Record, seat_kind_definition>)
        return game_data_catalog::seat_kinds;
    else if constexpr (std::is_same_v<Record, crafting_environment_definition>)
        return game_data_catalog::crafting_environments;
    else if constexpr (std::is_same_v<Record, recipe_definition>)
        return game_data_catalog::recipes;
    else if constexpr (std::is_same_v<Record, mixture_component_definition>)
        return game_data_catalog::mixture_components;
    else
        return game_data_catalog::alloys;
}

auto valid_data_patch_id(std::string_view id) -> bool;
// The data patch a record ID names.
auto data_patch_owner(std::string_view record_id) -> std::string_view;
auto record_id(std::string_view data_patch, uint32_t number) -> std::string;
// Empty unless the ID is "<data patch>:<number>" with a number from 1.
auto record_number(std::string_view record_id) -> std::optional<uint32_t>;
auto depends_on(const data_patch_manifest& manifest, std::string_view data_patch) -> bool;
// Under the data patch's ID as alias, or the first free one after it.
auto add_data_patch_dependency(data_patch_manifest& manifest, std::string_view data_patch) -> void;
auto remove_data_patch_dependency(data_patch_manifest& manifest, std::string_view data_patch) -> void;
// Takes the next record number of the manifest.
auto new_record_id(data_patch& patch) -> std::string;
// The data patch IDs found in the data directories: the root first, then by ID.
auto available_data_patches() -> std::vector<std::string>;
auto read_data_patch(std::string_view id) -> data_patch;
// Reads the data patch in the directory, which is named by its ID.
auto read_data_patch_directory(const std::filesystem::path& directory) -> data_patch;
// The root, then the chosen data patches in order.
auto new_game_load_order(std::span<const std::string> chosen) -> std::vector<std::string>;
// Writes into the directory the patch was read from, or a new one in the first data directory.
auto write_data_patch(data_patch& patch) -> void;
// Throws unless the root loads first and every dependency loads before the patches that need it.
auto check_load_order(std::span<const data_patch> load_order) -> void;
// Which patches of the load order the patch at `patch` depends on, directly or not.
auto data_patch_closure(std::span<const data_patch> load_order, size_t patch) -> std::vector<bool>;
// The records of the data patches merged in load order, not compiled. Throws naming the data
// patch and the record at fault.
auto merge_data_patches(std::span<const data_patch> load_order) -> compiled_game_content;

template <class T>
constexpr bool k_reference = serial::specialization_of<T, catalog_reference>::value;

// Calls f(path, reference) for every catalog_reference within the value at path
// (game_data_error.hpp).
template <class T, class F>
auto for_each_reference(const T& value, F&& f, const std::string& path = {}) -> void {
    if constexpr (k_reference<T>)
        f(path, value);
    else if constexpr (serial::vector<T>)
        for (size_t i = 0; i < value.size(); ++i)
            for_each_reference(value[i], f, fmt::format("{}/{}", path, i));
    else if constexpr (serial::optional<T>) {
        if (value)
            for_each_reference(*value, f, path);
    } else if constexpr (serial::variant<T>)
        std::visit([&](const auto& alternative) { for_each_reference(alternative, f, path); }, value);
    else if constexpr (serial::object<T>)
        serial::for_each_member(value, [&](std::string_view name, const auto& member) { for_each_reference(member, f, path.empty() ? std::string{name} : fmt::format("{}/{}", path, name)); });
}

namespace detail {
template <class T>
auto same_json(const T& a, const T& b) -> bool { return serial::to_json(a) == serial::to_json(b); }
template <class T, class F>
auto write_difference(std::string& out, const std::string& path, const T& base, const T& value, F& on_replaced) -> void;
template <class T, class F>
auto write_member_differences(std::string& out, const std::string& path, const T& base, const T& value, F& on_replaced) -> void {
    serial::for_each_member_pair(base, value, [&](std::string_view name, const auto& base_member, const auto& member) {
        if (path.empty() && name == "id")
            return;
        if (same_json(base_member, member))
            return;
        if (out.back() != '{')
            out += ',';
        serial::append_json(out, name);
        out += ':';
        detail::write_difference(out, path.empty() ? std::string{name} : path + "/" + std::string{name}, base_member, member, on_replaced);
    });
}
// Writes JSON that merge_json turns `base` into `value` with. Calls on_replaced(path, base, value)
// for each part written whole.
template <class T, class F>
auto write_difference(std::string& out, const std::string& path, const T& base, const T& value, F& on_replaced) -> void {
    if constexpr (serial::object<T> && !k_reference<T>) {
        out += '{';
        write_member_differences(out, path, base, value, on_replaced);
        out += '}';
        return;
    } else if constexpr (serial::optional<T>) {
        if (base && value) {
            write_difference(out, path, *base, *value, on_replaced);
            return;
        }
    } else if constexpr (serial::tagged_variant<T>) {
        if (base.index() == value.index()) {
            std::visit([&](const auto& alternative) {
                using A  = std::remove_cvref_t<decltype(alternative)>;
                out     += "{\"type\":";
                serial::append_json(out, serial_tag(&alternative));
                write_member_differences(out, path, std::get<A>(base), alternative, on_replaced);
                out += '}';
            },
                       value);
            return;
        }
    }
    serial::append_json(out, value);
    on_replaced(path, base, value);
}
}

// The record as the data patch at `patch` sees it: its definition with the overrides of the
// patches it depends on, directly or not. Empty when none of them defines it.
template <class Record>
auto data_patch_base(std::span<const data_patch> load_order, size_t patch, std::string_view id) -> std::optional<Record> {
    const auto            v_closure = data_patch_closure(load_order, patch);
    std::optional<Record> record;
    for (size_t i = 0; i < patch; ++i)
        if (v_closure[i])
            for (const auto& entry : load_order[i].catalogs[std::to_underlying(catalog_of_record<Record>())])
                if (entry.id == id && (record || data_patch_owner(id) == load_order[i].id))
                    serial::merge_json(entry.json, record ? *record : record.emplace());
    return record;
}
// The entry for a record that the data patch defines (no base) or overrides.
template <class Record>
auto data_patch_entry_of(const std::optional<Record>& base, const Record& value) -> data_patch_entry {
    if (!base)
        return {value.id, serial::to_json(value)};
    std::string out{"{\"id\":"};
    serial::append_json(out, value.id);
    auto ignore = [](std::string_view, const auto&, const auto&) {};
    detail::write_member_differences(out, {}, *base, value, ignore);
    return {value.id, out + '}'};
}
