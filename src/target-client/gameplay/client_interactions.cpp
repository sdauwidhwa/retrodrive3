#include "gameplay/character_walker.hpp"
#include "gameplay/client_state.hpp"
#include "gameplay/game_content.hpp"
#include "gameplay/game_state.hpp"
#include <fmt/format.h>
#include <fmt/ranges.h>

namespace {
constexpr float k_aim_limit = 12.0f;

auto loose_items_name(const vessel_state& vessel) -> std::string {
    if (!vessel.inventories || vessel.inventories->empty())
        return std::string{part_definition(vessel.posed->parts.front().kind).name};
    std::vector<std::string> v_stacks;
    for (const auto& stack : vessel.inventories->front().inventories.front().content)
        v_stacks.push_back(fmt::format("{} × {}", item_definition_of(stack.kind).name, stack.count));
    return fmt::format("{}", fmt::join(v_stacks, ", "));
}

// Along the unit ray to where it enters the sphere, if it does ahead.
auto ray_sphere(glm::dvec3 origin, glm::dvec3 direction, glm::dvec3 center, double radius) -> std::optional<double> {
    const auto offset = center - origin;
    const auto along  = glm::dot(offset, direction);
    const auto miss2  = glm::dot(offset, offset) - along * along;
    if (miss2 > radius * radius || along + radius <= 0)
        return std::nullopt;
    return std::max(0.0, along - std::sqrt(radius * radius - miss2));
}

auto ray_trunk(glm::dvec3 origin, glm::dvec3 direction, const tree& value) -> std::optional<double> {
    const glm::dvec3 up{value.up};
    const auto       offset = origin - value.base;
    const auto       across = direction - up * glm::dot(direction, up);
    const auto       from   = offset - up * glm::dot(offset, up);
    const double     a      = glm::dot(across, across);
    const double     b      = glm::dot(from, across);
    const double     radius = value.trunk_radius;
    const double     disc   = b * b - a * (glm::dot(from, from) - radius * radius);
    if (a <= 0 || disc < 0)
        return std::nullopt;
    const double entry = (-b - std::sqrt(disc)) / a;
    const double along = glm::dot(offset + direction * entry, up);
    if (entry <= 0 || along < 0 || along > value.height)
        return std::nullopt;
    return entry;
}
}

auto interaction_options(const client_state& client, const game_state& state) -> std::vector<interaction_option> {
    const auto walker = std::ranges::find(client.displayed_character_walkers, client.focus.character, &character_walker_state::id);
    if (client.focus.mode != player_game_control_mode::walker || walker == client.displayed_character_walkers.end() || !walker->inventories)
        return {};
    const auto&                     capabilities = character_walker_capabilities_of();
    const auto&                     inventories  = *walker->inventories;
    const auto                      here         = walker->position;
    const auto                      ahead        = client.camera.target - client.camera.position;
    const bool                      wz_ray       = glm::length(ahead) > 0;
    const auto                      direction    = wz_ray ? glm::normalize(ahead) : glm::dvec3{};
    std::vector<interaction_option> out;
    const bool                      wz_busy = wz_hands_busy(inventories);
    // Without an axe, the longest reach of any, so rows can name the axes.
    const auto*                     p_axe   = held_chopper(inventories, walker->id, walker->held_main_hand);
    double                          axe_reach{};
    std::vector<std::string_view>   axes;
    for (const auto& definition : game_content().items)
        if (const auto* p_chopping = find_module<chopping_module>(definition)) {
            axe_reach = std::max(axe_reach, p_chopping->reach);
            axes.push_back(definition.name);
        }
    if (p_axe)
        axe_reach = p_axe->reach;
    const auto*                   p_hammer = held_repairer(inventories, walker->id, walker->held_main_hand);
    double                        hammer_reach{};
    std::vector<std::string_view> hammers;
    for (const auto& definition : game_content().items)
        if (const auto* p_repairing = find_module<repairing_module>(definition)) {
            hammer_reach = std::max(hammer_reach, p_repairing->reach);
            hammers.push_back(definition.name);
        }
    if (p_hammer)
        hammer_reach = p_hammer->reach;
    const auto  axe_needed  = [&](std::string_view verb) { return wz_busy ? std::string{"Hands busy carrying"} : fmt::format("{}: needs a {} in hand", verb, fmt::join(axes, " or ")); };
    // A row needing another tool in the main hand takes the first quick item that works first, or
    // lets go of what the hand holds for one needing bare hands.
    const auto* p_main_held = held_stack(inventories, walker->id, walker->held_main_hand);
    const auto* p_off_held  = held_stack(inventories, walker->id, walker->held_off_hand);
    const auto  quick       = quick_items(inventory_definitions_of(container_kind::character_walker), inventories, {container_kind::character_walker, walker->id});
    const auto  quick_tool  = [&](auto wz_works) -> std::optional<std::pair<game_command, std::string>> {
        if (wz_busy)
            return std::nullopt;
        for (const auto& item : quick) {
            const auto& definition = item_definition_of(item.p_stack->kind);
            const auto* p_holdable = find_module<holdable_module>(definition);
            if (p_holdable && p_holdable->grip != item_grip::off_hand && item.p_stack != p_off_held && wz_works(definition))
                return std::pair{game_command{hold_item_command{.character = walker->id, .hand = hand_side::main, .item = held_item{item.inventory, item.p_stack->kind}}}, fmt::format("taking the {}", definition.name)};
        }
        return std::nullopt;
    };
    const auto let_go = [&]() -> std::optional<std::pair<game_command, std::string>> {
        if (wz_busy || !p_main_held)
            return std::nullopt;
        return std::pair{game_command{hold_item_command{.character = walker->id, .hand = hand_side::main}}, fmt::format("letting go of the {}", item_definition_of(p_main_held->kind).name)};
    };
    const auto quick_axe    = [&] { return quick_tool([](const item_definition& definition) { return find_module<chopping_module>(definition) != nullptr; }); };
    const auto quick_hammer = [&] { return quick_tool([](const item_definition& definition) { return find_module<repairing_module>(definition) != nullptr; }); };
    // A row that first takes a tool or lets go: actionable, and says so.
    const auto prepared     = [](interaction_option& row, const std::pair<game_command, std::string>& first, std::string label, game_command action) {
        row.label  = fmt::format("{}, {}", label, first.second);
        row.first  = first.first;
        row.action = std::move(action);
    };

    if (const auto seat = walker->seat_vessel ? displayed_seat(client, *walker) : std::nullopt)
        out.push_back({.object = std::string{part_definition(seat->second->kind).name}, .label = "Get off", .key = fmt::format("v{}p{}", seat->first->id, seat->second->id), .action = game_command{take_seat_command{.character = walker->id}}});

    const double vessel_reach = std::max({static_cast<double>(capabilities.seat_reach + 0.2f), static_cast<double>(capabilities.inventory_reach), axe_reach, hammer_reach});
    for (const auto& v : client.displayed_vessels) {
        if (!v.posed || glm::distance(here, v.position) > vessel_reach + structure_radius(*v.posed))
            continue;
        const auto inverse   = glm::conjugate(v.rotation);
        const auto hit       = wz_ray ? pick_structure(*v.posed, inverse * glm::vec3{client.camera.position - v.position}, inverse * glm::vec3{direction}, k_aim_limit) : std::nullopt;
        const bool wz_lone   = v.posed->parts.size() == 1;
        const bool wz_rooted = std::ranges::any_of(v.posed->parts, [](const structure_part& part) { return find_module<foundation_module>(part_definition(part.kind)) != nullptr; });
        for (const auto& part : v.posed->parts) {
            const auto         distance = glm::distance(here, v.position + glm::dvec3{v.rotation * part.position});
            const bool         wz_loose = wz_lone && part.kind == game_content().loose_items;
            interaction_option row{
                .object   = wz_loose ? loose_items_name(v) : std::string{part_definition(part.kind).name},
                .key      = fmt::format("v{}p{}", v.id, part.id),
                .distance = distance,
                .aim      = hit && hit->part == part.id ? std::optional<double>{hit->distance} : std::nullopt,
            };
            if (!walker->seat_vessel) {
                std::optional<uint16_t> chosen;
                std::pair<bool, double> chosen_rank{};
                for (uint16_t seat = 0;; ++seat) {
                    const auto handle = seat_position(part, seat);
                    if (!handle)
                        break;
                    const auto reach = glm::distance(here, v.position + glm::dvec3{v.rotation * *handle});
                    if (reach > capabilities.seat_reach + 0.2f)
                        continue;
                    const bool wz_taken = std::ranges::any_of(client.displayed_character_walkers, [&](const character_walker_state& other) { return other.id != walker->id && other.seat_vessel == v.id && other.seat_part == part.id && other.seat_index == seat; });
                    if (const std::pair rank{wz_taken, reach}; !chosen || rank < chosen_rank) {
                        chosen      = seat;
                        chosen_rank = rank;
                    }
                }
                if (chosen) {
                    const auto* p_kind = seat_kind_of(part, *chosen);
                    row.label          = chosen_rank.first ? "Seat taken" : fmt::format("Take the {}", p_kind ? p_kind->name : "seat");
                    row.action         = chosen_rank.first ? interaction_action{
                    }
                                                           : game_command{take_seat_command{.character = walker->id, .vessel = v.id, .part = part.id, .seat_index = *chosen}};
                    out.push_back(row);
                }
            }
            if (find_module<choppable_module>(part_definition(part.kind)) && part_bounds_distance(part, inverse * glm::vec3{here - v.position}) <= axe_reach) {
                const auto verb  = find_module<foundation_module>(part_definition(part.kind)) ? "Fell" : "Cut up";
                const auto label = fmt::format("{} ({:.0f}%)", verb, part.damage * 100);
                const auto chop  = game_command{
                    gather_command{.character = walker->id, .target = chopped_part{v.id, part.id}}
                };
                row.action = {};
                if (!wz_choppable(*v.posed, part))
                    row.label = wz_rooted ? "Fell it first" : "Holds the rest together";
                else if (p_axe) {
                    row.label  = label;
                    row.action = chop;
                } else if (const auto axe = quick_axe())
                    prepared(row, *axe, label, chop);
                else
                    row.label = axe_needed(verb);
                out.push_back(row);
                row.first.reset();
            }
            // Cutting up a part damages it too; that is not for repairing.
            if (!find_module<choppable_module>(part_definition(part.kind)) && part.damage > 0 && part_bounds_distance(part, inverse * glm::vec3{here - v.position}) <= hammer_reach) {
                const auto label  = fmt::format("Repair ({:.0f}% damaged)", part.damage * 100);
                const auto repair = game_command{
                    gather_command{.character = walker->id, .target = repaired_part{v.id, part.id}}
                };
                row.action = {};
                if (p_hammer) {
                    row.label  = label;
                    row.action = repair;
                } else if (const auto hammer = quick_hammer())
                    prepared(row, *hammer, label, repair);
                else
                    row.label = wz_busy ? std::string{"Hands busy carrying"} : fmt::format("Repair: needs a {} in hand", fmt::join(hammers, " or "));
                out.push_back(row);
                row.first.reset();
            }
            if (distance > capabilities.inventory_reach)
                continue;
            if (!part_inventory_definitions(part.kind).empty()) {
                row.label  = "Open";
                row.action = container_ref{container_kind::vessel_part, v.id, part.id};
                out.push_back(row);
            }
            if (wz_lone && (wz_loose || game_content().part_items[part.kind.value])) {
                row.label  = "Pick up";
                row.action = game_command{
                    pick_up_command{.character = walker->id, .vessel = v.id}
                };
                out.push_back(row);
            }
        }
    }

    // Without a tool for a deposit, the longest reach of any, so the row can name the tools.
    double reach_any = capabilities.bare_hands.reach;
    for (const auto& definition : game_content().items)
        if (const auto* p_extractor = find_module<hand_extractor_module>(definition))
            reach_any = std::max(reach_any, p_extractor->reach);
    for (const auto& shown : client.displayed_deposits) {
        if (shown.value.id.kind != deposit_class::finite)
            continue;
        const auto* p_extractor = held_extractor(inventories, walker->id, walker->held_main_hand, shown.value.resource);
        const auto  distance    = glm::distance(here, shown.value.center) - shown.value.radius;
        if (distance > (p_extractor ? p_extractor->reach : reach_any))
            continue;
        interaction_option row{
            .object   = std::string{deposit_name(shown.value)},
            .key      = fmt::format("d{},{},{}", shown.value.id.x, shown.value.id.y, shown.value.id.z),
            .distance = distance,
            .aim      = wz_ray ? ray_sphere(client.camera.position, direction, shown.value.center, deposit_display_radius(shown)) : std::nullopt,
        };
        const auto grade  = deposit_grade_text(shown.value);
        const auto label  = fmt::format("Gather {} ({} left{}{})", item_definition_of(shown.value.content.kind).name, shown.remaining, grade.empty() ? "" : " · ", grade);
        const auto gather = game_command{
            gather_command{.character = walker->id, .target = shown.value.id}
        };
        const auto wz_bare = std::ranges::contains(capabilities.bare_hands.resources, shown.value.resource, [](const auto& reference) { return reference.index; });
        const auto tool    = quick_tool([&](const item_definition& definition) {
            const auto* p_tool = find_module<hand_extractor_module>(definition);
            return p_tool && std::ranges::contains(p_tool->resources, shown.value.resource, [](const auto& reference) { return reference.index; });
        });
        if (p_extractor) {
            row.label  = label;
            row.action = gather;
        } else if (tool)
            prepared(row, *tool, label, gather);
        else if (const auto empty = wz_bare ? let_go() : std::nullopt)
            prepared(row, *empty, label, gather);
        else if (wz_busy)
            row.label = "Hands busy carrying";
        else {
            std::vector<std::string_view> tools;
            for (const auto& definition : game_content().items)
                if (const auto* p_tool = find_module<hand_extractor_module>(definition); p_tool && std::ranges::contains(p_tool->resources, shown.value.resource, [](const auto& reference) { return reference.index; }))
                    tools.push_back(definition.name);
            if (std::ranges::contains(capabilities.bare_hands.resources, shown.value.resource, [](const auto& reference) { return reference.index; }))
                tools.push_back("empty main hand");
            row.label = tools.empty() ? std::string{"No tool gathers it"} : fmt::format("Needs a {} in hand", fmt::join(tools, " or "));
        }
        out.push_back(std::move(row));
    }

    // Trunks standing in the character's tree cell and the 26 around it.
    const auto center = tree_cell_of(here);
    const auto felled = state.felled_trees();
    for (int64_t z = -1; z <= 1; ++z)
        for (int64_t y = -1; y <= 1; ++y)
            for (int64_t x = -1; x <= 1; ++x)
                for (const auto& value : *state.trees_in_cell({center.x + x, center.y + y, center.z + z})) {
                    const auto distance = tree_trunk_distance(value, here);
                    if (distance > std::max(capabilities.bare_hands.reach, axe_reach) || felled->contains(value.id))
                        continue;
                    const auto&                   species = tree_species_of(value.species);
                    const auto                    count   = tree_snap_count(value);
                    const auto                    left    = count - std::min(state.tree_snapped(value.id), count);
                    std::vector<std::string_view> names;
                    for (const auto& item : species.snap_items)
                        names.push_back(item_definition_of(item.index).name);
                    interaction_option row{
                        .object   = species.name,
                        .key      = fmt::format("t{},{},{}#{}", value.id.cell.x, value.id.cell.y, value.id.cell.z, value.id.index),
                        .distance = distance,
                        .aim      = wz_ray ? ray_trunk(client.camera.position, direction, value) : std::nullopt,
                    };
                    const auto gather = game_command{
                        gather_command{.character = walker->id, .target = value.id}
                    };
                    // The row for what is in hand comes first.
                    std::array<std::optional<interaction_option>, 2> rows;
                    if (distance <= capabilities.bare_hands.reach) {
                        auto&      snap  = rows[0].emplace(row);
                        const auto label = fmt::format("Snap off {} ({} left)", fmt::join(names, " and "), left);
                        if (!left)
                            snap.label = "Nothing left to snap off";
                        else if (wz_bare_hands(inventories, walker->id, walker->held_main_hand)) {
                            snap.label  = label;
                            snap.action = gather;
                        } else if (const auto empty = let_go())
                            prepared(snap, *empty, label, gather);
                        else
                            snap.label = "Hands busy carrying";
                    }
                    if (distance <= axe_reach) {
                        auto& fell = rows[1].emplace(row);
                        if (p_axe) {
                            fell.label  = "Fell";
                            fell.action = gather;
                        } else if (const auto axe = quick_axe())
                            prepared(fell, *axe, "Fell", gather);
                        else
                            fell.label = axe_needed("Fell");
                    }
                    if (p_axe)
                        std::swap(rows[0], rows[1]);
                    for (auto& value : rows)
                        if (value)
                            out.push_back(std::move(*value));
                }

    // Stopping shows how far the unit or stroke under way is, and for a part how much is cut.
    std::string stop = fmt::format("Stop gathering, {:.0f}%", walker->extract_fraction * 100);
    if (const auto* p_part = walker->extract ? std::get_if<chopped_part>(&*walker->extract) : nullptr)
        if (const auto v = std::ranges::find(client.displayed_vessels, p_part->vessel, &vessel_state::id); v != client.displayed_vessels.end() && v->posed)
            if (const auto part = std::ranges::find(v->posed->parts, p_part->part, &structure_part::id); part != v->posed->parts.end())
                stop = fmt::format("Stop cutting, {:.0f}% cut", part->damage * 100);
    if (const auto* p_part = walker->extract ? std::get_if<repaired_part>(&*walker->extract) : nullptr)
        if (const auto v = std::ranges::find(client.displayed_vessels, p_part->vessel, &vessel_state::id); v != client.displayed_vessels.end() && v->posed)
            if (const auto part = std::ranges::find(v->posed->parts, p_part->part, &structure_part::id); part != v->posed->parts.end())
                stop = fmt::format("Stop repairing, {:.0f}% damaged", part->damage * 100);
    bool wz_stop_shown = false;
    for (auto& row : out)
        if (const auto* p_command = std::get_if<game_command>(&row.action))
            if (const auto* p_gather = std::get_if<gather_command>(p_command); p_gather && walker->extract && p_gather->target == walker->extract && !row.first) {
                row.label     = stop;
                row.action    = game_command{gather_command{.character = walker->id}};
                wz_stop_shown = true;
            }
    if (walker->extract && !wz_stop_shown)
        out.push_back({.object = "Gathering", .label = stop, .key = "gathering", .distance = -1, .action = game_command{gather_command{.character = walker->id}}});
    std::ranges::stable_sort(out, [](const interaction_option& a, const interaction_option& b) { return std::tie(a.distance, a.key) < std::tie(b.distance, b.key); });
    return out;
}

auto select_interaction(client_state& client, const std::vector<interaction_option>& options, float scroll) -> std::optional<size_t> {
    if (options.empty()) {
        client.interaction_picked.reset();
        return std::nullopt;
    }
    std::string aimed;
    double      nearest = std::numeric_limits<double>::infinity();
    for (const auto& option : options)
        if (option.aim && *option.aim < nearest) {
            nearest = *option.aim;
            aimed   = option.key;
        }
    const auto row_index = [&](const std::string& key, size_t row) -> std::optional<size_t> {
        size_t seen = 0;
        for (size_t i = 0; i < options.size(); ++i)
            if (options[i].key == key && seen++ == row)
                return i;
        return std::nullopt;
    };
    std::optional<size_t> selected;
    if (auto& picked = client.interaction_picked) {
        if (picked->aimed == aimed)
            selected = row_index(picked->key, picked->row);
        if (!selected)
            picked.reset();
    }
    if (!selected) {
        const auto first = std::ranges::find(options, aimed, &interaction_option::key);
        selected         = first == options.end() || aimed.empty() ? 0 : static_cast<size_t>(first - options.begin());
    }
    if (scroll != 0) {
        selected   = scroll > 0 ? (*selected ? *selected - 1 : 0) : std::min(*selected + 1, options.size() - 1);
        size_t row = 0;
        for (size_t i = 0; i < *selected; ++i)
            row += options[i].key == options[*selected].key;
        client.interaction_picked = client_state::interaction_pick{options[*selected].key, row, aimed};
    }
    return selected;
}

auto drop_carried(const character_walker_state& walker, float speed) -> std::optional<drop_item_command> {
    if (!walker.inventories)
        return std::nullopt;
    const auto& inventories = *walker.inventories;
    for (size_t i = 0; i < inventories.size(); ++i)
        for (uint32_t s = 0; s < inventories[i].content.size(); ++s)
            if (const auto& stack = inventories[i].content[s]; item_definition_of(stack.kind).category == item_category::bulky)
                return drop_item_command{
                    .character = walker.id,
                    .source    = {{container_kind::character_walker, walker.id}, static_cast<uint8_t>(i)},
                    .stack     = s,
                    .kind      = stack.kind,
                    .count     = stack.count,
                    .speed     = speed,
                };
    return std::nullopt;
}
