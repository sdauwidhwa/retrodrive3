#include "ui/inspector_window.hpp"
#include "gameplay/vessel.hpp"
#include "ui/dom_widgets.hpp"
#include "utils/utf8.hpp"

namespace {
constexpr float k_name_width = 230, k_indent = 14;

auto find_item(const std::vector<inventory_instance>& inventories, item_id id) -> const item_stack* {
    for (const auto& inventory : inventories)
        for (const auto& stack : inventory.content) {
            if (stack.id == id)
                return &stack;
            if (const auto* p_inside = find_item(stack.inventories, id))
                return p_inside;
        }
    return nullptr;
}
auto find_item(const client_state& client, item_id id) -> const item_stack* {
    for (const auto& walker : client.displayed_character_walkers)
        if (walker.inventories)
            if (const auto* p_stack = find_item(*walker.inventories, id))
                return p_stack;
    for (const auto& vessel : client.displayed_vessels)
        if (vessel.inventories)
            for (const auto& part : *vessel.inventories)
                if (const auto* p_stack = find_item(part.inventories, id))
                    return p_stack;
    return nullptr;
}

auto inventories(inspector_rows& out, std::string_view name, std::span<const inventory_definition> definitions, const std::vector<inventory_instance>& held) -> void {
    if (!out.begin(name, fmt::format("{} {}", held.size(), held.size() == 1 ? "inventory" : "inventories")))
        return;
    for (size_t i = 0; i < held.size(); ++i)
        out.add(i < definitions.size() ? std::string_view{definitions[i].name} : std::string_view{"?"}, held[i]);
    out.end();
}

// Fills the rows for the object and returns the window's title; none once the object is gone.
auto fill(inspector_rows& out, const client_state& client, const inspected_object& target) -> std::optional<std::string> {
    if (const auto* p_part = std::get_if<hovered_vessel_part>(&target)) {
        const auto vessel = std::ranges::find(client.displayed_vessels, p_part->vessel, &vessel_state::id);
        if (vessel == client.displayed_vessels.end() || !vessel->layout)
            return std::nullopt;
        const auto part = std::ranges::find(vessel->layout->parts, p_part->part, &structure_part::id);
        if (part == vessel->layout->parts.end())
            return std::nullopt;
        const auto& definition = part_definition(part->kind);
        if (out.begin("State")) {
            out.add("Part", *part);
            if (const auto* p_container = find_module<gameplay_container_module>(definition)) {
                static const std::vector<inventory_instance> k_empty;
                const auto*                                  p_held = vessel->inventories ? find_part_inventories(*vessel->inventories, part->id) : nullptr;
                inventories(out, "Stored", p_container->inventories, p_held ? p_held->inventories : k_empty);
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
        if (out.begin("State")) {
            out.add("Character", *walker);
            if (walker->inventories)
                inventories(out, "Inventories", inventory_definitions_of(container_kind::character_walker), *walker->inventories);
            out.end();
        }
        if (out.begin("Properties")) {
            out.add("Character", actor_definition_of(container_kind::character_walker));
            out.end();
        }
        return fmt::format("Character {}", walker->id);
    }
    if (const auto* p_monolith = std::get_if<hovered_faction_monolith>(&target)) {
        const auto monolith = std::ranges::find(client.faction_monoliths, p_monolith->faction, &faction_monolith::faction);
        if (monolith == client.faction_monoliths.end())
            return std::nullopt;
        const auto* p_faction = find_faction(client.factions, monolith->faction);
        if (out.begin("State")) {
            out.add("Monolith", *monolith);
            if (p_faction)
                out.add("Faction", *p_faction);
            out.end();
        }
        return p_faction ? fmt::format("Monolith of {}", p_faction->name) : std::string{"Monolith"};
    }
    const auto* p_stack = find_item(client, std::get<inspected_item>(target).item);
    if (!p_stack)
        return std::nullopt;
    const auto& definition = item_definition_of(p_stack->kind);
    if (out.begin("State")) {
        out.add("Item", *p_stack);
        out.end();
    }
    if (out.begin("Properties")) {
        out.add("Item", definition);
        out.end();
    }
    return definition.name;
}
}

auto inspector_window::prepare(dom_tree& tree, handle_dom_node parent, const client_state& client, glm::vec2 extent, dom_interaction_state& interaction) -> void {
    if (!target)
        return hide(tree, interaction);
    if (m_window.bounds.size == glm::vec2{}) {
        m_window.bounds = {
            {std::max(16.0f, extent.x - 520 - 16), 80             },
            {520,            std::min(720.0f,      extent.y - 140)}
        };
        m_window.minimum = {360, 200};
    }
    if (!interaction.wz_dragging())
        m_window.cancel_drag();
    inspector_rows rows(m_toggled);
    auto           title = fill(rows, client, *target);
    if (!title) {
        rows.rows.clear();
        rows.rows.push_back({.path = "gone", .name = "Gone", .value = "No longer in view or no longer exists."});
        title = m_title.empty() ? std::string{"Inspector"} : m_title;
    }
    const auto same_rows = [&] {
        return rows.rows.size() == m_rows.size() && std::ranges::equal(rows.rows, m_rows, [](const inspector_row& a, const inspector_row& b) {
                   return a.path == b.path && a.wz_compound == b.wz_compound && a.wz_expanded == b.wz_expanded;
               });
    };
    if (m_shown != target) {
        m_view.scroll_to_top();
        m_wz_dirty = true;
    }
    if (!tree.get(m_window.frame())) {
        m_window.raise();
        m_wz_dirty = true;
    }
    const bool wz_same = same_rows();
    m_rows             = std::move(rows.rows);
    if (m_wz_dirty || *title != m_title || !wz_same)
        rebuild(tree, parent, *title, extent, interaction);
    else
        for (size_t i = 0; i < m_rows.size(); ++i)
            if (auto* p_value = tree.get(m_v_values[i]))
                p_value->text = to_u32string(m_rows[i].value);
    m_window.layout(tree, extent);
}

auto inspector_window::hide(dom_tree& tree, dom_interaction_state& interaction) -> void {
    if (!tree.get(m_window.frame()))
        return;
    interaction.reset(tree);
    tree.destroy(m_window.frame());
    m_window.cancel_drag();
}

auto inspector_window::rebuild(dom_tree& tree, handle_dom_node parent, std::string_view title, glm::vec2 extent, dom_interaction_state& interaction) -> void {
    interaction.reset(tree);
    tree.destroy(m_window.frame());
    m_window.cancel_drag();
    m_wz_dirty = false;
    m_shown    = target;
    m_title    = std::string{title};
    m_window.create(tree, parent, to_u32string(fmt::format("Inspect · {}", title)), std::nullopt, {.on_close = [this] { target.reset(); }});
    const auto panel = dom_panel(tree, m_window.content(), {.flex_grow = 1});
    m_view.create(tree, panel, {.flex_grow = 1});
    const auto list           = m_view.content();
    tree.get(list)->style.gap = 1;
    m_v_values.clear();
    for (const auto& row : m_rows) {
        const auto line      = dom_row(tree, list, {.highlight_color = row.wz_compound ? ui_theme::k_hover : glm::vec4{}});
        const auto name_box  = tree.create_box({.width_mode = dom_size_mode::fixed, .width = k_name_width, .padding_left = k_indent * row.depth, .flex_shrink = 0}, line);
        const auto name      = row.wz_compound ? fmt::format("{} {}", row.wz_expanded ? "▾" : "▸", row.name) : row.name;
        const auto name_tint = row.depth == 0 ? ui_theme::k_accent : row.wz_compound ? ui_theme::k_text
                                                                                     : ui_theme::k_text_muted;
        tree.create_text(to_u32string(name), {.color = name_tint}, {}, name_box);
        const auto value_box = tree.create_box({.width_mode = dom_size_mode::fixed, .flex_grow = 1}, line);
        m_v_values.push_back(tree.create_text(to_u32string(row.value), {.color = row.wz_compound ? ui_theme::k_text_muted : ui_theme::k_text}, {}, value_box));
        if (row.wz_compound)
            tree.get(line)->on_click = [this, path = row.path] {
                if (!m_toggled.erase(path))
                    m_toggled.insert(path);
                m_wz_dirty = true;
            };
        if (!row.description.empty())
            tree.get(line)->tooltip = [description = row.description](dom_tree& tree, handle_dom_node box) { tree.create_text(to_u32string(description), {.color = ui_theme::k_text}, {}, box); };
    }
    m_window.layout(tree, extent);
}
