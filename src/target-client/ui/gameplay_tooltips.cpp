#include "ui/gameplay_tooltips.hpp"
#include "utils/utf8.hpp"
#include <fmt/format.h>

namespace {
constexpr size_t k_listed_stacks = 12;

auto line(dom_tree& tree, handle_dom_node parent, std::string_view value, glm::vec4 color = ui_theme::k_text_muted) -> handle_dom_node {
    return tree.create_text(to_u32string(value), {.color = color}, {}, parent);
}
auto litres(double volume) -> std::string { return fmt::format("{:.1f} L", volume * 1000); }
auto kilograms(double mass) -> std::string { return fmt::format("{:.1f} kg", mass); }

auto category_name(item_category category) -> std::string_view {
    switch (category) {
    case item_category::back:
        return "Back";
    case item_category::torso:
        return "Torso";
    default:
        return "General";
    }
}

auto add_inventories(dom_tree& tree, handle_dom_node box, std::span<const inventory_definition> definitions, const std::shared_ptr<const std::vector<inventory_instance>>& p_inventories) -> void {
    if (!p_inventories)
        return;
    for (size_t i = 0; i < definitions.size() && i < p_inventories->size(); ++i) {
        const auto& definition = definitions[i];
        const auto& content    = (*p_inventories)[i].content;
        const auto  name       = definition.name.empty() ? std::string{"Holds"} : definition.name;
        if (definition.wz_worn)
            line(tree, box, fmt::format("{} · worn, {} of {}", name, content.size(), definition.item_limit), ui_theme::k_info);
        else
            line(tree, box, fmt::format("{} · {} of {}", name, litres(inventory_volume((*p_inventories)[i])), litres(definition.capacity_volume)), ui_theme::k_info);
        for (size_t s = 0; s < content.size() && s < k_listed_stacks; ++s) {
            const auto row = tree.create_box({.padding_left = 8, .highlight_color = ui_theme::k_hover}, box);
            line(tree, row, fmt::format("{} × {}", item_definition_of(content[s].kind).name, content[s].count), ui_theme::k_text);
            tree.get(row)->tooltip = item_stack_tooltip(std::shared_ptr<const item_stack>(p_inventories, &content[s]));
        }
        if (content.size() > k_listed_stacks)
            line(tree, box, fmt::format("  and {} more", content.size() - k_listed_stacks));
        else if (content.empty())
            line(tree, box, "  Empty");
    }
}

// The owner, and how it and the viewer's faction regard each other.
struct faction_relation {
    std::string    owner;
    bool           wz_own{}, wz_npc{};
    faction_stance theirs{}, yours{};
};
auto relation_of(const client_state& client, faction_id owner) -> faction_relation {
    const auto* p_owner = find_faction(client.factions, owner);
    const auto* p_mine  = find_faction(client.factions, client.faction);
    return {.owner  = faction_name(client.factions, owner),
            .wz_own = owner == client.faction,
            .wz_npc = p_owner && p_owner->wz_npc,
            .theirs = p_owner ? stance_toward(*p_owner, client.faction) : faction_stance::neutral,
            .yours  = p_mine ? stance_toward(*p_mine, owner) : faction_stance::neutral};
}
auto add_relation(dom_tree& tree, handle_dom_node box, const faction_relation& relation) -> void {
    if (relation.wz_own) {
        line(tree, box, fmt::format("{} · your faction", relation.owner), ui_theme::k_info);
        return;
    }
    line(tree, box, fmt::format("{}{}", relation.owner, relation.wz_npc ? " · NPC faction" : ""), ui_theme::k_info);
    line(tree, box, fmt::format("Their stance: {} · yours: {}", faction_stance_name(relation.theirs), faction_stance_name(relation.yours)));
}

auto identity_of(const hovered_world_object& object) -> std::uint64_t {
    const auto [id, part] = std::visit(
        [](const auto& hovered) -> std::pair<std::uint64_t, std::uint64_t> {
            using hovered_type = std::decay_t<decltype(hovered)>;
            if constexpr (std::is_same_v<hovered_type, hovered_vessel_part>)
                return {hovered.vessel, hovered.part};
            else if constexpr (std::is_same_v<hovered_type, hovered_cargo_crate>)
                return {hovered.crate, 0};
            else if constexpr (std::is_same_v<hovered_type, hovered_faction_monolith>)
                return {hovered.faction, 0};
            else
                return {hovered.character, 0};
        },
        object);
    return ((object.index() + 1) * 0x9E3779B97F4A7C15ull) ^ (id * 0xBF58476D1CE4E5B9ull) ^ part;
}
}

auto item_stack_tooltip(std::shared_ptr<const item_stack> p_stack) -> dom_tooltip_build {
    return [p_stack = std::move(p_stack)](dom_tree& tree, handle_dom_node box) {
        const auto& stack      = *p_stack;
        const auto& definition = item_definition_of(stack.kind);
        line(tree, box, definition.name, ui_theme::k_text);
        if (wz_flexible(stack.kind))
            line(tree, box, fmt::format("{} · {} each · folded {}, full {}", category_name(definition.category), kilograms(definition.mass), litres(definition.volume_folded), litres(definition.volume_full)));
        else
            line(tree, box, fmt::format("{} · {} · {} each", category_name(definition.category), kilograms(definition.mass), litres(definition.volume_full)));
        if (stack.count > 1 || !stack.inventories.empty())
            line(tree, box, fmt::format("{} in the stack · {} · {} in all", stack.count, kilograms(item_mass(stack)), litres(item_volume(stack))));
        if (stack.traits.quality)
            line(tree, box, fmt::format("Quality {:.0f}%", *stack.traits.quality * 100));
        if (const auto* p_extractor = find_module<hand_extractor_module>(definition))
            line(tree, box, fmt::format("Hand extractor · reach {:.1f} m · {:.1f} s per unit", p_extractor->reach, p_extractor->seconds_per_unit));
        add_inventories(tree, box, definition.inventories, std::shared_ptr<const std::vector<inventory_instance>>(p_stack, &stack.inventories));
    };
}

auto world_object_tooltip(const client_state& client, const hovered_world_object& object) -> dom_tooltip_source {
    dom_tooltip_source source{.identity = identity_of(object)};
    if (const auto* p_part = std::get_if<hovered_vessel_part>(&object)) {
        const auto vessel = std::ranges::find(client.displayed_vessels, p_part->vessel, &vessel_state::id);
        if (vessel == client.displayed_vessels.end() || !vessel->layout)
            return {};
        const auto part = std::ranges::find(vessel->layout->parts, p_part->part, &structure_part::id);
        if (part == vessel->layout->parts.end())
            return {};
        source.build = [part = *part, vessel_id = vessel->id, parts = vessel->layout->parts.size(), relation = relation_of(client, vessel->faction)](dom_tree& tree, handle_dom_node box) {
            const auto& definition = part_definition(part.kind);
            line(tree, box, definition.name, ui_theme::k_text);
            line(tree, box, fmt::format("{} · {}", definition.category, kilograms(part_mass(part))));
            if (!definition.description.empty())
                line(tree, box, definition.description);
            line(tree, box, fmt::format("Vessel {} · {} part{}", vessel_id, parts, parts == 1 ? "" : "s"));
            add_relation(tree, box, relation);
        };
    } else if (const auto* p_crate = std::get_if<hovered_cargo_crate>(&object)) {
        const auto crate = std::ranges::find(client.displayed_cargo_crates, p_crate->crate, &cargo_crate_state::id);
        if (crate == client.displayed_cargo_crates.end())
            return {};
        source.build = [crate = *crate](dom_tree& tree, handle_dom_node box) {
            const auto& definition = actor_definition_of(container_kind::cargo_crate);
            line(tree, box, fmt::format("Cargo crate {}", crate.id), ui_theme::k_text);
            line(tree, box, crate.inventories ? kilograms(definition.mass + inventories_mass(*crate.inventories)) : kilograms(definition.mass));
            if (crate.carrier)
                line(tree, box, fmt::format("Carried by vessel {}", crate.carrier));
            add_inventories(tree, box, definition.inventories, crate.inventories);
        };
    } else if (const auto* p_walker = std::get_if<hovered_character_walker>(&object)) {
        const auto walker = std::ranges::find(client.displayed_character_walkers, p_walker->character, &character_walker_state::id);
        if (walker == client.displayed_character_walkers.end())
            return {};
        const auto* p_player = find_faction_player(client.factions, walker->player);
        source.build         = [walker = *walker, relation = relation_of(client, walker->faction), player = p_player ? p_player->profile : std::string{}](dom_tree& tree, handle_dom_node box) {
            const auto& definition = actor_definition_of(container_kind::character_walker);
            line(tree, box, fmt::format("Character {}", walker.id), ui_theme::k_text);
            if (!player.empty())
                line(tree, box, fmt::format("Played by {}", player));
            line(tree, box, walker.inventories ? fmt::format("{} with what it carries", kilograms(definition.mass + inventories_mass(*walker.inventories))) : kilograms(definition.mass));
            if (walker.station_vessel)
                line(tree, box, fmt::format("At a station of vessel {}", walker.station_vessel));
            add_relation(tree, box, relation);
        };
    } else if (const auto* p_monolith = std::get_if<hovered_faction_monolith>(&object)) {
        source.build = [relation = relation_of(client, p_monolith->faction)](dom_tree& tree, handle_dom_node box) {
            line(tree, box, "Monolith", ui_theme::k_text);
            line(tree, box, "It marks where a faction holds ground.");
            add_relation(tree, box, relation);
        };
    }
    return source;
}
