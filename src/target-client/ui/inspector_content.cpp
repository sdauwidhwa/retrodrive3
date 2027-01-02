#include "ui/inspector_content.hpp"
#include "gameplay/terrain.hpp"
#include "gameplay/vessel.hpp"
#include "gameplay/wind.hpp"
#include "ui/item_material_text.hpp"
#include "utils/serial/json.hpp"
#include <fmt/ranges.h>
#include <fstream>
#include <sstream>

auto inspector_settings_load(const std::filesystem::path& file) -> inspector_settings {
    std::ifstream in(file, std::ios::binary);
    if (!in)
        return {};
    std::stringstream text;
    text << in.rdbuf();
    return serial::from_json<inspector_settings>(text.str());
}

auto inspector_settings_save(const std::filesystem::path& file, const inspector_settings& settings) -> void {
    std::filesystem::create_directories(file.parent_path());
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out << serial::to_json(settings);
    if (!out)
        throw std::runtime_error(fmt::format("cannot write {}", file.string()));
}

auto pins_of(inspector_settings& settings, const inspected_object& object) -> std::vector<std::string>& {
    switch (object.index()) {
    case 0:
        return settings.part_pins;
    case 1:
        return settings.character_pins;
    case 2:
        return settings.monolith_pins;
    default:
        return settings.item_pins;
    }
}

namespace {
constexpr size_t k_listed_stacks = 12;

auto litres(double volume) -> std::string { return fmt::format("{:.1f} L", volume * 1000); }
auto kilograms(double mass) -> std::string { return fmt::format("{:.1f} kg", mass); }

auto category_name(item_category category) -> std::string_view {
    switch (category) {
    case item_category::back:
        return "Back";
    case item_category::torso:
        return "Torso";
    case item_category::waist:
        return "Waist";
    case item_category::attachment:
        return "Attachment";
    case item_category::bulky:
        return "Bulky, carried in both hands";
    case item_category::held:
        return "Held";
    default:
        return "General";
    }
}
auto grip_name(item_grip grip) -> std::string_view {
    switch (grip) {
    case item_grip::two_hands:
        return "two hands";
    case item_grip::main_hand:
        return "main hand only";
    case item_grip::off_hand:
        return "off hand only";
    default:
        return "one hand";
    }
}

auto find_item(const std::shared_ptr<const std::vector<inventory_instance>>& p_inventories, item_id id) -> std::shared_ptr<const item_stack> {
    for (const auto& inventory : *p_inventories)
        for (const auto& stack : inventory.content) {
            if (stack.id == id)
                return {p_inventories, &stack};
            if (auto p_inside = find_item({p_inventories, &stack.inventories}, id))
                return p_inside;
        }
    return nullptr;
}
auto find_item(const client_state& client, item_id id) -> std::shared_ptr<const item_stack> {
    for (const auto& walker : client.displayed_character_walkers)
        if (walker.inventories)
            if (auto p_stack = find_item(walker.inventories, id))
                return p_stack;
    for (const auto& vessel : client.displayed_vessels)
        if (vessel.inventories)
            for (const auto& part : *vessel.inventories)
                if (auto p_stack = find_item({vessel.inventories, &part.inventories}, id))
                    return p_stack;
    return nullptr;
}

// What each inventory holds, each stack a row that stands for it.
auto contents(inspector_rows& out, std::span<const inventory_definition> definitions, const std::shared_ptr<const std::vector<inventory_instance>>& p_inventories) -> void {
    if (!p_inventories || definitions.empty() || !out.begin("Contents"))
        return;
    for (size_t i = 0; i < definitions.size() && i < p_inventories->size(); ++i) {
        const auto& definition = definitions[i];
        const auto& content    = (*p_inventories)[i].content;
        auto        name       = definition.name.empty() ? std::string{"Holds"} : definition.name;
        if (definition.wz_quick)
            name += " · quick";
        if (definition.length_limit > 0)
            name += fmt::format(" · up to {:.1f} m", definition.length_limit);
        const auto value = definition.wz_worn ? fmt::format("worn, {} of {}", content.size(), definition.item_limit)
                                              : fmt::format("{} of {}", litres(inventory_volume((*p_inventories)[i])), litres(definition.capacity_volume));
        if (!out.begin(name, content.empty() ? value + " · empty" : value))
            continue;
        for (size_t s = 0; s < content.size() && s < k_listed_stacks; ++s)
            out.add_text(item_definition_of(content[s].kind).name, fmt::format("× {}", content[s].count), {p_inventories, &content[s]});
        if (content.size() > k_listed_stacks)
            out.add_text("More", fmt::format("{} stacks", content.size() - k_listed_stacks));
        out.end();
    }
    out.end();
}

auto relation(inspector_rows& out, const client_state& client, faction_id owner) -> void {
    const auto* p_owner = find_faction(client.factions, owner);
    const auto* p_mine  = find_faction(client.factions, client.faction);
    const auto  name    = faction_name(client.factions, owner);
    if (owner == client.faction) {
        out.add_text("Owner", fmt::format("{} · your faction", name));
        return;
    }
    out.add_text("Owner", fmt::format("{}{}", name, p_owner && p_owner->wz_npc ? " · NPC faction" : ""));
    const auto theirs = p_owner ? stance_toward(*p_owner, client.faction) : faction_stance::neutral;
    const auto yours  = p_mine ? stance_toward(*p_mine, owner) : faction_stance::neutral;
    out.add_text("Stances", fmt::format("theirs {} · yours {}", faction_stance_name(theirs), faction_stance_name(yours)));
}

auto inventories(inspector_rows& out, std::string_view name, std::span<const inventory_definition> definitions, const std::vector<inventory_instance>& held) -> void {
    if (!out.begin(name, fmt::format("{} {}", held.size(), held.size() == 1 ? "inventory" : "inventories")))
        return;
    for (size_t i = 0; i < held.size(); ++i)
        out.add(i < definitions.size() ? std::string_view{definitions[i].name} : std::string_view{"?"}, held[i]);
    out.end();
}
}

auto inspect_item_stack(inspector_rows& out, const std::shared_ptr<const item_stack>& p_stack) -> std::string {
    const auto& stack      = *p_stack;
    const auto& definition = item_definition_of(stack.kind);
    if (out.begin("Summary")) {
        if (wz_flexible(stack.kind))
            out.add_text("Kind", fmt::format("{} · {} each · folded {}, full {}", category_name(definition.category), kilograms(definition.mass), litres(definition.volume_folded), litres(definition.volume_full)));
        else
            out.add_text("Kind", fmt::format("{} · {} · {} each", category_name(definition.category), kilograms(definition.mass), litres(definition.volume_full)));
        if (stack.count > 1 || !stack.inventories.empty())
            out.add_text("Stack", fmt::format("{} · {} · {} in all", stack.count, kilograms(item_mass(stack)), litres(item_volume(stack))));
        if (const auto composition = item_composition(stack); !composition.empty()) {
            out.add_text("Made of", composition_text(composition));
            if (const auto metal = metal_text(composition); !metal.empty())
                out.add_text("Metal", metal);
        }
        if (definition.use != material_use::none)
            out.add_text("Qualities", qualities_text(stack.traits.material.qualities));
        if (const auto* p_holdable = find_module<holdable_module>(definition))
            out.add_text("Held", fmt::format("in {} · {:.1f} m long", grip_name(p_holdable->grip), p_holdable->length));
        if (const auto* p_extractor = find_module<hand_extractor_module>(definition)) {
            std::vector<std::string_view> deposits;
            for (const auto& resource : p_extractor->resources)
                deposits.push_back(deposit_resource_of(resource.index).finite_name);
            out.add_text("Extracts", fmt::format("{} · reach {:.1f} m · {:.1f} s per unit", fmt::join(deposits, ", "), p_extractor->reach, p_extractor->seconds_per_unit));
        }
        contents(out, definition.inventories, std::shared_ptr<const std::vector<inventory_instance>>(p_stack, &stack.inventories));
        out.end();
    }
    if (out.begin("State")) {
        out.add("Item", stack);
        out.end();
    }
    if (out.begin("Properties")) {
        out.add("Item", definition);
        out.end();
    }
    return definition.name;
}

auto inspect_object(inspector_rows& out, const client_state& client, uint64_t terrain_seed, const inspected_object& target) -> std::optional<std::string> {
    if (const auto* p_part = std::get_if<hovered_vessel_part>(&target)) {
        const auto vessel = std::ranges::find(client.displayed_vessels, p_part->vessel, &vessel_state::id);
        if (vessel == client.displayed_vessels.end() || !vessel->layout)
            return std::nullopt;
        const auto part = std::ranges::find(vessel->layout->parts, p_part->part, &structure_part::id);
        if (part == vessel->layout->parts.end())
            return std::nullopt;
        const auto&                                            definition = part_definition(part->kind);
        std::shared_ptr<const std::vector<inventory_instance>> p_stored;
        if (vessel->inventories)
            if (const auto* p_entry = find_part_inventories(*vessel->inventories, part->id))
                p_stored = {vessel->inventories, &p_entry->inventories};
        if (out.begin("Summary")) {
            out.add_text("Kind", fmt::format("{} · {}", definition.category, kilograms(part_mass(*part))));
            if (definition.use != material_use::none)
                out.add_text("Qualities", qualities_text(part->material.qualities));
            if (!part->material.composition.empty())
                out.add_text("Metal", fmt::format("{}, {}", metal_text(part->material.composition), composition_text(part->material.composition)));
            if (part->damage > 0)
                out.add_text("Damage", fmt::format("{:.0f}%", part->damage * 100));
            if (const auto speed = rotor_speed(*vessel->layout, vessel->shafts, part->id))
                out.add_text("Turning", fmt::format("{:.1f} rad/s · {:.0f} rpm", *speed, *speed * 60 / glm::two_pi<float>()));
            if (const auto* p_propeller = find_module<shaft_propeller_module>(definition)) {
                const auto speed            = rotor_speed(*vessel->layout, vessel->shafts, part->id).value_or(0.0f);
                const auto [center, turned] = vessel_body_frame(*vessel, 0);
                const auto posed            = std::ranges::find(vessel->posed->parts, part->id, &structure_part::id);
                const auto point            = center + glm::dvec3{turned * (posed->position + posed->rotation * p_propeller->application_point)};
                const auto air              = terrain_system::environment_at(terrain_seed, point);
                const auto wind             = wind_at(terrain_seed, point, air);
                const auto airflow          = glm::conjugate(turned * posed->rotation) * (wind - vessel->linear_velocity);
                const auto advance          = -glm::dot(airflow, propeller_head(*p_propeller, airflow) * p_propeller->thrust_direction);
                out.add_text("Thrust", fmt::format("{:.1f} N in {:.3f} kg/m³ air", propeller_load_of(*p_propeller, speed, advance, static_cast<float>(air.air_density / terrain_system::k_sea_level_air_density)).thrust, air.air_density));
                out.add_text("Wind", fmt::format("{:.1f} m/s · {:.1f} m/s through the rotor", glm::length(wind), std::abs(advance)));
            }
            if (const auto machine = std::ranges::find(vessel->crafting_machines, part->id, &crafting_machine_state::part); machine != vessel->crafting_machines.end()) {
                const auto& recipe = recipe_definition_of(machine->recipe);
                out.add_text("Making", fmt::format("{} · {:.1f} of {:.1f} kJ", recipe.name, std::min(machine->work, recipe.work) / 1000, recipe.work / 1000));
            }
            if (const auto* p_excavator = find_module<excavator_module>(definition)) {
                const auto digging = std::ranges::find(vessel->excavators, part->id, &excavator_state::part);
                const auto found   = digging != vessel->excavators.end() ? deposit_at(terrain_seed, digging->deposit) : std::nullopt;
                out.add_text("Digging", found ? fmt::format("{} · {:.0f} of {:.0f} J", deposit_name(*found), std::min(digging->work, p_excavator->work_per_unit / found->ease), p_excavator->work_per_unit / found->ease) : fmt::format("nothing: no deposit within {:.0f} m, or its output is full", p_excavator->reach));
            }
            if (find_module<torsion_spring_module>(definition)) {
                const auto wind = std::ranges::find(vessel->shafts.winds, part->id, &spring_wind::part);
                out.add_text("Wound", fmt::format("{:.1f} rad", wind != vessel->shafts.winds.end() ? wind->angle : 0.0f));
            }
            if (!definition.description.empty())
                out.add_text("About", definition.description);
            const auto parts = vessel->layout->parts.size();
            out.add_text("Vessel", fmt::format("{} · {} part{}", vessel->id, parts, parts == 1 ? "" : "s"));
            relation(out, client, vessel->faction);
            contents(out, part_inventory_definitions(part->kind), p_stored);
            out.end();
        }
        if (out.begin("State")) {
            out.add("Part", *part);
            if (const auto* p_container = find_module<gameplay_container_module>(definition)) {
                static const std::vector<inventory_instance> k_empty;
                inventories(out, "Stored", p_container->inventories, p_stored ? *p_stored : k_empty);
            }
            out.add("Vessel", *vessel);
            out.add("Vessel layout", *vessel->layout);
            out.end();
        }
        if (out.begin("Properties")) {
            out.add("Part", definition);
            out.end();
        }
        return definition.name;
    }
    if (const auto* p_character = std::get_if<hovered_character_walker>(&target)) {
        const auto walker = std::ranges::find(client.displayed_character_walkers, p_character->character, &character_walker_state::id);
        if (walker == client.displayed_character_walkers.end())
            return std::nullopt;
        const auto& definition = actor_definition_of(container_kind::character_walker);
        if (out.begin("Summary")) {
            if (const auto* p_player = find_faction_player(client.factions, walker->player))
                out.add_text("Player", p_player->profile);
            out.add_text("Mass", walker->inventories ? fmt::format("{} with what it carries", kilograms(definition.mass + inventories_mass(*walker->inventories))) : kilograms(definition.mass));
            if (walker->seat_vessel)
                out.add_text("Seat", fmt::format("on vessel {}", walker->seat_vessel));
            relation(out, client, walker->faction);
            contents(out, inventory_definitions_of(container_kind::character_walker), walker->inventories);
            out.end();
        }
        if (out.begin("State")) {
            out.add("Character", *walker);
            if (walker->inventories)
                inventories(out, "Inventories", inventory_definitions_of(container_kind::character_walker), *walker->inventories);
            out.end();
        }
        if (out.begin("Properties")) {
            out.add("Character", definition);
            out.end();
        }
        return fmt::format("Character {}", walker->id);
    }
    if (const auto* p_monolith = std::get_if<hovered_faction_monolith>(&target)) {
        const auto monolith = std::ranges::find(client.faction_monoliths, p_monolith->faction, &faction_monolith::faction);
        if (monolith == client.faction_monoliths.end())
            return std::nullopt;
        const auto* p_faction = find_faction(client.factions, monolith->faction);
        if (out.begin("Summary")) {
            out.add_text("About", "It marks where a faction holds ground.");
            relation(out, client, monolith->faction);
            out.end();
        }
        if (out.begin("State")) {
            out.add("Monolith", *monolith);
            if (p_faction)
                out.add("Faction", *p_faction);
            out.end();
        }
        return p_faction ? fmt::format("Monolith of {}", p_faction->name) : std::string{"Monolith"};
    }
    const auto p_stack = find_item(client, std::get<inspected_item>(target).item);
    if (!p_stack)
        return std::nullopt;
    return inspect_item_stack(out, p_stack);
}
