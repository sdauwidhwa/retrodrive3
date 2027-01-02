#include "gameplay/game_content.hpp"
#include "gameplay/data_patch.hpp"
#include "gameplay/game_data_error.hpp"
#include "log/log.hpp"
#include "utils/serial/binary.hpp"
#include <atomic>
#include <fmt/ranges.h>
#include <mutex>

namespace {
std::atomic<const compiled_game_content*>                 p_active_content;
std::mutex                                                retained_mutex;
std::vector<std::shared_ptr<const compiled_game_content>> v_retained_content;

auto valid_name(std::string_view name, bool wz_dot) -> bool {
    return !name.empty() && std::ranges::all_of(name, [&](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || (wz_dot && c == '.'); });
}
auto valid_id(std::string_view id, std::span<const std::string> data_patches) -> bool {
    return record_number(id) && std::ranges::contains(data_patches, data_patch_owner(id));
}

template <class Record, class Compile>
auto compile_catalog(std::vector<Record>& catalog, std::span<const std::string> data_patches, std::string_view what, Compile&& compile) -> void {
    if (catalog.size() > std::numeric_limits<uint16_t>::max())
        throw std::runtime_error(fmt::format("{} has more than {} records", what, std::numeric_limits<uint16_t>::max()));
    for (size_t i = 0; i < catalog.size(); ++i) {
        auto& record = catalog[i];
        if (!valid_id(record.id, data_patches)) {
            const auto problem = fmt::format("has an invalid ID \"{}\": want <data patch>:<number>, the number from 1", record.id);
            throw game_data_error(record.id, "id", problem, fmt::format("{} record {} {}", what, i, problem));
        }
        if (!valid_name(record.editor_name, true))
            throw game_data_error(record.id, "editor_name", "needs an editor name of a-z, 0-9, _ and .", fmt::format("{} {} needs an editor name of a-z, 0-9, _ and .", what, record.id));
        for (size_t j = 0; j < i; ++j)
            if (catalog[j].id == record.id)
                throw game_data_error(record.id, "id", "is defined twice", fmt::format("{} {} is defined twice", what, record.id));
        try {
            compile(record);
        } catch (const game_data_field_error& error) {
            throw game_data_error(record.id, error.path, error.what(), fmt::format("{} {} {}", what, record.id, error.what()));
        } catch (const std::exception& error) {
            throw game_data_error(record.id, {}, error.what(), fmt::format("{} {} {}", what, record.id, error.what()));
        }
    }
}

template <class Record>
auto resolve(const compiled_game_content& content, catalog_reference<Record>& reference, std::string path) -> void {
    const auto& catalog = catalog_of<Record>(content);
    for (size_t i = 0; i < catalog.size(); ++i)
        if (catalog[i].id == reference.id) {
            reference.index = {static_cast<uint16_t>(i)};
            return;
        }
    throw game_data_field_error(std::move(path), "refers to " + reference.id + ", which does not exist");
}

template <class Record>
auto required(const compiled_game_content& content, std::string_view id) -> catalog_index<Record> {
    const auto& catalog = catalog_of<Record>(content);
    for (size_t i = 0; i < catalog.size(); ++i)
        if (catalog[i].id == id) {
            if (catalog[i].engine_hardcoded_referenced.empty())
                throw game_data_error(std::string{id}, "engine_hardcoded_referenced", "is required by the engine, so engine_hardcoded_referenced must say how", fmt::format("{} is required by the engine, so engine_hardcoded_referenced must say how", id));
            return {static_cast<uint16_t>(i)};
        }
    throw game_data_error(std::string{id}, {}, "is required by the engine", fmt::format("game data needs {}", id));
}
}

auto compile_game_content(compiled_game_content content) -> compiled_game_content {
    for (const auto& patch : content.data_patches)
        if (!valid_name(patch, false) || std::ranges::count(content.data_patches, patch) > 1)
            throw std::runtime_error(fmt::format("invalid or repeated data patch \"{}\": want a-z, 0-9 and _", patch));
    const auto& patches             = content.data_patches;
    const auto  resolve_composition = [&](std::vector<mixture_entry>& entries) {
        double total{};
        for (size_t i = 0; i < entries.size(); ++i) {
            resolve(content, entries[i].component, fmt::format("composition/{}/component", i));
            if (!(entries[i].share > 0 && entries[i].share <= 1))
                throw game_data_field_error(fmt::format("composition/{}/share", i), "needs a share above 0 up to 1");
            total += entries[i].share;
        }
        if (!entries.empty() && std::abs(total - 1) > 1e-4)
            throw game_data_field_error("composition", "needs shares adding up to 1");
    };
    compile_catalog(content.mixture_components, patches, "mixture component", [](const auto& record) {
        if (record.name.empty())
            throw game_data_field_error("name", "needs a name");
    });
    compile_catalog(content.alloys, patches, "alloy", [&](auto& record) {
        if (record.parent)
            resolve(content, *record.parent, "parent");
        for (size_t r = 0; r < record.rules.size(); ++r) {
            resolve(content, record.rules[r].component, fmt::format("rules/{}/component", r));
            if (content.mixture_components[record.rules[r].component.index.value].family != mixture_family::metal)
                throw game_data_field_error(fmt::format("rules/{}/component", r), "needs a metal: alloys are judged by their metals alone");
        }
    });
    check_alloy_catalog(content.alloys);
    compile_catalog(content.connection_kinds, patches, "connection kind", [](const auto& record) { compile_connection_kind_definition(record); });
    compile_catalog(content.crafting_environments, patches, "crafting environment", [](const auto&) {});
    compile_catalog(content.seat_kinds, patches, "seat kind", [](const auto& record) {
        if (record.axes.size() > k_seat_axes || record.buttons.size() > k_seat_buttons)
            throw game_data_field_error(record.axes.size() > k_seat_axes ? "axes" : "buttons", "allows at most 4");
        for (const auto& [field, names] : {
                 std::pair{"axes",    &record.axes   },
                 std::pair{"buttons", &record.buttons}
        })
            for (size_t i = 0; i < names->size(); ++i)
                if ((*names)[i].empty())
                    throw game_data_field_error(fmt::format("{}/{}", field, i), "needs a name");
        const auto positive = [](float value) { return value > 0 && std::isfinite(value); };
        for (size_t b = 0; b < record.behaviours.size(); ++b)
            std::visit(
                [&]<class B>(const B& value) {
                    if constexpr (std::is_same_v<B, seat_behaviour_turn_hinge>) {
                        if (value.axis >= record.axes.size())
                            throw game_data_field_error(fmt::format("behaviours/{}/axis", b), "needs one of the seat kind's axes");
                        if (!positive(value.degrees_per_second))
                            throw game_data_field_error(fmt::format("behaviours/{}/degrees_per_second", b), "needs a positive rate");
                    } else if constexpr (std::is_same_v<B, seat_behaviour_turn_crank>) {
                        if (value.axis >= record.axes.size())
                            throw game_data_field_error(fmt::format("behaviours/{}/axis", b), "needs one of the seat kind's axes");
                    } else {
                        for (size_t c = 0; c < value.commands.size(); ++c) {
                            if (value.commands[c].axis >= record.axes.size())
                                throw game_data_field_error(fmt::format("behaviours/{}/commands/{}/axis", b, c), "needs one of the seat kind's axes");
                            if (std::ranges::count(value.commands, value.commands[c].command, &seat_vessel_command::command) > 1)
                                throw game_data_field_error(fmt::format("behaviours/{}/commands/{}/command", b, c), "is given twice");
                        }
                        if (!positive(value.maintained_per_second))
                            throw game_data_field_error(fmt::format("behaviours/{}/maintained_per_second", b), "needs a positive rate");
                    }
                },
                record.behaviours[b]);
    });
    compile_catalog(content.parts, patches, "part", [&](auto& record) {
        compile_part_definition(record);
        for (size_t s = 0; s < record.sockets.size(); ++s)
            resolve(content, record.sockets[s].kind, fmt::format("sockets/{}/kind", s));
        for (size_t m = 0; m < record.modules.size(); ++m)
            if (auto* p_seats = std::get_if<seat_module>(&record.modules[m])) {
                if (p_seats->seats.empty() || p_seats->seats.size() > std::numeric_limits<uint16_t>::max())
                    throw game_data_field_error(fmt::format("modules/{}/seats", m), "needs at least one seat");
                for (size_t s = 0; s < p_seats->seats.size(); ++s)
                    resolve(content, p_seats->seats[s].kind, fmt::format("modules/{}/seats/{}/kind", m, s));
            } else if (auto* p_machine = std::get_if<crafting_machine_module>(&record.modules[m]))
                resolve(content, p_machine->environment, fmt::format("modules/{}/environment", m));
            else if (auto* p_environment = std::get_if<crafting_environment_module>(&record.modules[m]))
                resolve(content, p_environment->environment, fmt::format("modules/{}/environment", m));
    });
    compile_catalog(content.items, patches, "item", [&](auto& record) {
        compile_item_definition(record);
        resolve_composition(record.composition);
        for (size_t m = 0; m < record.modules.size(); ++m)
            if (auto* p_environment = std::get_if<crafting_environment_module>(&record.modules[m]))
                resolve(content, p_environment->environment, fmt::format("modules/{}/environment", m));
            else if (auto* p_extractor = std::get_if<hand_extractor_module>(&record.modules[m]))
                for (size_t r = 0; r < p_extractor->resources.size(); ++r)
                    resolve(content, p_extractor->resources[r], fmt::format("modules/{}/resources/{}", m, r));
    });
    // Parts compile before items, so the items they yield resolve now.
    for (auto& part : content.parts)
        for (size_t m = 0; m < part.modules.size(); ++m)
            if (auto* p_chopped = std::get_if<choppable_module>(&part.modules[m]))
                for (size_t y = 0; y < p_chopped->yields.size(); ++y)
                    try {
                        resolve(content, p_chopped->yields[y].item, fmt::format("modules/{}/yields/{}/item", m, y));
                    } catch (const game_data_field_error& error) {
                        throw game_data_error(part.id, "modules", error.what(), fmt::format("{} {}", part.id, error.what()));
                    }
    content.part_items.assign(content.parts.size(), std::nullopt);
    content.item_parts.assign(content.items.size(), std::nullopt);
    for (size_t p = 0; p < content.parts.size(); ++p) {
        const auto& part = content.parts[p];
        if (part.shape.kind)
            continue;
        if (content.items.size() >= std::numeric_limits<uint16_t>::max())
            throw std::runtime_error("items and parts without parameters together have too many records");
        const auto& bounds    = part.geometry->bounds_maximum - part.geometry->bounds_minimum;
        const auto  volume    = double{bounds.x} * bounds.y * bounds.z;
        content.part_items[p] = item_kind{static_cast<uint16_t>(content.items.size())};
        content.item_parts.push_back(part_kind{static_cast<uint16_t>(p)});
        const auto* p_storage = find_module<gameplay_container_module>(part);
        const auto* p_item    = find_module<part_item_module>(part);
        content.items.push_back({.id = part.id, .editor_name = part.editor_name, .name = part.name, .category = p_item ? p_item->category : item_category::general, .mass = part.geometry->volume * part.density, .volume_folded = volume, .volume_full = volume, .inventories = p_storage ? p_storage->inventories : std::vector<inventory_definition>{}, .use = part.use});
        try {
            compile_item_definition(content.items.back());
        } catch (const game_data_field_error& error) {
            throw game_data_error(part.id, "modules", error.what(), fmt::format("{} stored as an item {}", part.id, error.what()));
        }
    }
    compile_catalog(content.character_action_states, patches, "character action state", [&](auto& record) {
        if (record.parent)
            resolve(content, *record.parent, "parent");
    });
    check_character_action_state_catalog(content.character_action_states);
    content.character_action_state_children = character_action_state_children(content.character_action_states);
    compile_catalog(content.actors, patches, "actor", [&](auto& record) {
        const auto positive = [](float value) { return value > 0 && std::isfinite(value); };
        if (!positive(record.mass))
            throw game_data_field_error("mass", "needs a positive mass");
        if (const auto& walker = record.walker)
            for (const auto& [name, value] : {
                     std::pair{"walk_speed",        walker->walk_speed       },
                     {"walk_acceleration", walker->walk_acceleration},
                     {"jump_speed",        walker->jump_speed       },
                     {"thrust_force",      walker->thrust_force     },
                     {"seat_reach",        walker->seat_reach       },
                     {"inventory_reach",   walker->inventory_reach  },
                     {"build_reach",       walker->build_reach      }
            })
                if (!positive(value))
                    throw game_data_field_error(fmt::format("walker/{}", name), "needs positive movement and reach");
        if (auto& walker = record.walker) {
            compile_hand_extractor_module(walker->bare_hands, "walker/bare_hands/");
            for (size_t r = 0; r < walker->bare_hands.resources.size(); ++r)
                resolve(content, walker->bare_hands.resources[r], fmt::format("walker/bare_hands/resources/{}", r));
            resolve(content, walker->action_state_root, "walker/action_state_root");
            if (content.character_action_states[walker->action_state_root.index.value].parent)
                throw game_data_field_error("walker/action_state_root", "needs a character action state without a parent");
        }
    });
    compile_catalog(content.deposit_resources, patches, "deposit resource", [&](auto& record) {
        resolve(content, record.item, "item");
        if (!(record.ease_minimum > 0 && record.ease_minimum <= record.ease_maximum && std::isfinite(record.ease_maximum)))
            throw game_data_field_error("ease_minimum", "needs a range of ease above 0");
        float most{};
        for (size_t c = 0; c < record.components.size(); ++c) {
            auto& entry = record.components[c];
            resolve(content, entry.component, fmt::format("components/{}/component", c));
            if (!(entry.minimum >= 0 && entry.minimum <= entry.maximum && entry.maximum <= 1))
                throw game_data_field_error(fmt::format("components/{}/minimum", c), "needs a range of shares from 0 to 1");
            most += entry.maximum;
        }
        if (record.components.empty() == record.remainder.has_value())
            throw game_data_field_error("remainder", "is given if and only if components are");
        if (record.remainder) {
            resolve(content, *record.remainder, "remainder");
            if (std::ranges::contains(record.components, record.remainder->index, [](const auto& entry) { return entry.component.index; }))
                throw game_data_field_error("remainder", "is also one of the components");
            if (most >= 1)
                throw game_data_field_error("components", "needs maximum shares adding up to less than 1, leaving room for the remainder");
        }
    });
    compile_catalog(content.tree_species, patches, "tree species", [&](auto& record) {
        compile_tree_species_definition(record);
        for (size_t i = 0; i < record.snap_items.size(); ++i)
            resolve(content, record.snap_items[i], fmt::format("snap_items/{}", i));
        resolve(content, record.root_part, "root_part");
        resolve(content, record.trunk_part, "trunk_part");
        resolve(content, record.crown_part, "crown_part");
        const auto check_part = [&](const catalog_reference<structure_part_definition>& reference, std::string_view field, bool wz_crown, bool wz_root) {
            const auto& part = content.parts[reference.index.value];
            if (!part.shape.kind || std::holds_alternative<crown_shape>(*part.shape.kind) != wz_crown || (!wz_crown && !std::holds_alternative<cylinder_shape>(*part.shape.kind)) ||
                (wz_crown && std::get<crown_shape>(*part.shape.kind).canopy != record.canopy) || !find_module<choppable_module>(part) || (find_module<foundation_module>(part) != nullptr) != wz_root)
                throw game_data_field_error(std::string{field}, wz_crown ? "needs a choppable part with a crown of the species' canopy shape" : wz_root ? "needs a choppable cylinder part with a foundation"
                                                                                                                                                        : "needs a choppable cylinder part without a foundation");
        };
        check_part(record.root_part, "root_part", false, true);
        check_part(record.trunk_part, "trunk_part", false, false);
        check_part(record.crown_part, "crown_part", true, false);
    });
    compile_catalog(content.biomes, patches, "biome", [&](auto& record) {
        compile_biome_definition(record);
        if (record.parent)
            resolve(content, *record.parent, "parent");
        for (size_t d = 0; d < record.deposits.size(); ++d)
            resolve(content, record.deposits[d].resource, fmt::format("deposits/{}/resource", d));
        for (size_t t = 0; t < record.trees.size(); ++t)
            resolve(content, record.trees[t].species, fmt::format("trees/{}/species", t));
    });
    check_biome_catalog(content.biomes);
    compile_catalog(content.recipes, patches, "recipe", [&](auto& record) {
        resolve(content, record.environment, "environment");
        const bool wz_machine = std::ranges::any_of(content.parts, [&](const structure_part_definition& part) {
            const auto* p_machine = find_module<crafting_machine_module>(part);
            return p_machine && p_machine->environment.index == record.environment.index;
        });
        if (!(record.work >= 0 && std::isfinite(record.work)) || (record.work > 0) != wz_machine)
            throw game_data_field_error("work", wz_machine ? "needs positive work for a crafting machine's recipe" : "needs no work without a crafting machine for its environment");
        if (record.outputs.empty())
            throw game_data_field_error("outputs", "needs at least one output");
        for (const auto& [field, stacks] : {
                 std::pair{"inputs",  &record.inputs },
                 std::pair{"outputs", &record.outputs}
        })
            for (size_t s = 0; s < stacks->size(); ++s) {
                auto&      stack = (*stacks)[s];
                const auto path  = fmt::format("{}/{}", field, s);
                if (!stack.item == !stack.part)
                    throw game_data_field_error(path, "needs exactly one of item and part");
                if (stack.contains) {
                    if (stacks == &record.outputs || !stack.item || stack.count != 1)
                        throw game_data_field_error(path + "/contains", "is for an input item, whose count is then 1");
                    resolve(content, stack.contains->component, path + "/contains/component");
                    if (!(stack.contains->mass > 0 && std::isfinite(stack.contains->mass)))
                        throw game_data_field_error(path + "/contains/mass", "needs a positive mass");
                }
                if (stack.count == 0 || stack.count > k_item_stack_limit)
                    throw game_data_field_error(path + "/count", "needs a count of 1 to 1000000");
                item_kind item{};
                if (stack.item) {
                    resolve(content, *stack.item, path + "/item");
                    item = stack.item->index;
                } else {
                    resolve(content, *stack.part, path + "/part");
                    if (!content.part_items[stack.part->index.value]) {
                        if (stacks == &record.inputs || stack.count != 1 || wz_machine)
                            throw game_data_field_error(path + "/part", "has parameters, so it can only be a single output, built in place");
                        continue;
                    }
                    item = *content.part_items[stack.part->index.value];
                }
                if (stacks == &record.inputs && !content.items[item.value].inventories.empty())
                    throw game_data_field_error(path, "is a container item, and container items cannot be crafting inputs yet");
            }
        if (auto& slag = record.slag)
            for (auto* p_item : {&slag->rocky, &slag->metal}) {
                const auto path = p_item == &slag->rocky ? "slag/rocky" : "slag/metal";
                resolve(content, *p_item, path);
                if (!content.items[p_item->index.value].inventories.empty())
                    throw game_data_field_error(path, "is a container item");
            }
        if (std::ranges::count_if(record.outputs, [&](const recipe_stack& stack) { return stack.part && !content.part_items[stack.part->index.value]; }) > 1)
            throw game_data_field_error("outputs", "has more than one part with parameters, but building in place places one");
    });
    content.character_walker = required<actor_definition>(content, engine_records::character_walker);
    if (!content.actors[content.character_walker.value].walker)
        throw game_data_error(std::string{engine_records::character_walker}, "walker", "needs walker capabilities", fmt::format("{} (the character walker) needs walker capabilities", engine_records::character_walker));
    content.loose_items       = required<structure_part_definition>(content, engine_records::loose_items);
    const auto& loose_items   = content.parts[content.loose_items.value];
    const auto* p_loose_store = find_module<gameplay_container_module>(loose_items);
    if (!loose_items.shape.kind || !std::holds_alternative<cube_shape>(*loose_items.shape.kind) || !p_loose_store || p_loose_store->inventories.size() != 1)
        throw game_data_error(std::string{engine_records::loose_items}, "shape", "needs a cube shape and one inventory", fmt::format("{} (loose items) needs a cube shape and a gameplay container with one inventory", engine_records::loose_items));

    uint64_t   hash = 14695981039346656037ull;
    const auto mix  = [&](const auto& catalog) {
        for (const auto byte : serial::to_binary(catalog))
            hash = (hash ^ byte) * 1099511628211ull;
    };
    mix(content.data_patches);
    mix(content.connection_kinds);
    mix(content.parts);
    mix(content.items);
    mix(content.actors);
    mix(content.deposit_resources);
    mix(content.biomes);
    mix(content.tree_species);
    mix(content.character_action_states);
    mix(content.seat_kinds);
    mix(content.crafting_environments);
    mix(content.recipes);
    mix(content.mixture_components);
    mix(content.alloys);
    content.hash = hash;
    return content;
}

auto load_game_content(std::span<const std::string> data_patches) -> std::shared_ptr<const compiled_game_content> {
    std::vector<data_patch> patches;
    for (const auto& id : data_patches)
        patches.push_back(read_data_patch(id));
    return compile_data_patches(std::move(patches));
}

auto compile_data_patches(std::vector<data_patch> load_order) -> std::shared_ptr<const compiled_game_content> {
    auto compiled    = compile_game_content(merge_data_patches(load_order));
    compiled.sources = std::make_shared<const std::vector<data_patch>>(std::move(load_order));
    auto content     = std::make_shared<const compiled_game_content>(std::move(compiled));
    log_info("Game data loaded: data patches {}, content hash {:016x}", fmt::join(content->data_patches, ", "), content->hash);
    return content;
}

auto activate_game_content(std::shared_ptr<const compiled_game_content> content) -> void {
    std::scoped_lock lock(retained_mutex);
    p_active_content.store(content.get(), std::memory_order_release);
    v_retained_content.push_back(std::move(content));
}

auto wz_game_content_active() -> bool { return p_active_content.load(std::memory_order_acquire) != nullptr; }

auto game_content() -> const compiled_game_content& {
    const auto* p_content = p_active_content.load(std::memory_order_acquire);
    if (!p_content)
        throw std::logic_error("no game data is active: a game loads it when it is created, loaded or joined");
    return *p_content;
}

namespace {
template <class Record>
auto active_catalog_size() noexcept -> size_t {
    const auto* p_content = p_active_content.load(std::memory_order_acquire);
    return p_content ? catalog_of<Record>(*p_content).size() : 0;
}
}
template <>
auto catalog_size<connection_kind_definition>() noexcept -> size_t { return active_catalog_size<connection_kind_definition>(); }
template <>
auto catalog_size<structure_part_definition>() noexcept -> size_t { return active_catalog_size<structure_part_definition>(); }
template <>
auto catalog_size<item_definition>() noexcept -> size_t { return active_catalog_size<item_definition>(); }
template <>
auto catalog_size<actor_definition>() noexcept -> size_t { return active_catalog_size<actor_definition>(); }
template <>
auto catalog_size<deposit_resource_definition>() noexcept -> size_t { return active_catalog_size<deposit_resource_definition>(); }
template <>
auto catalog_size<biome_definition>() noexcept -> size_t { return active_catalog_size<biome_definition>(); }
template <>
auto catalog_size<tree_species_definition>() noexcept -> size_t { return active_catalog_size<tree_species_definition>(); }
template <>
auto catalog_size<character_action_state_definition>() noexcept -> size_t { return active_catalog_size<character_action_state_definition>(); }
template <>
auto catalog_size<seat_kind_definition>() noexcept -> size_t { return active_catalog_size<seat_kind_definition>(); }
template <>
auto catalog_size<crafting_environment_definition>() noexcept -> size_t { return active_catalog_size<crafting_environment_definition>(); }
template <>
auto catalog_size<mixture_component_definition>() noexcept -> size_t { return active_catalog_size<mixture_component_definition>(); }
template <>
auto catalog_size<alloy_definition>() noexcept -> size_t { return active_catalog_size<alloy_definition>(); }
template <>
auto catalog_size<recipe_definition>() noexcept -> size_t { return active_catalog_size<recipe_definition>(); }
