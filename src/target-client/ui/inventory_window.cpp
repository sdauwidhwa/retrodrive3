#include "ui/inventory_window.hpp"
#include "gameplay/game_content.hpp"
#include "ui/dom_widgets.hpp"
#include "ui/gameplay_tooltips.hpp"
#include "ui/item_material_text.hpp"

namespace {
constexpr float k_tree_width   = 210;
constexpr float k_indent       = 14;
constexpr float k_icon_size    = 10;
constexpr float k_drag_slop    = 4;
constexpr float k_count_width  = 56;
constexpr float k_volume_width = 84;
constexpr float k_mass_width   = 84;

auto text(dom_tree& tree, handle_dom_node parent, std::string_view value, glm::vec4 color = ui_theme::k_text, dom_style style = {}) -> handle_dom_node {
    return tree.create_text(to_u32string(value), {.color = color, .warn_fractional_glyphs = true}, style, parent);
}
auto cell(dom_tree& tree, handle_dom_node row, float width, std::string_view value, glm::vec4 color = ui_theme::k_text) -> void {
    text(tree, tree.create_box({.width_mode = dom_size_mode::fixed, .width = width, .flex_shrink = 0}, row), value, color);
}
// Text sized to its content inside a row; bare text in a row gets no width.
auto fitted(dom_tree& tree, handle_dom_node row, std::string_view value, glm::vec4 color) -> handle_dom_node {
    return text(tree, tree.create_box({.width_mode = dom_size_mode::fit, .flex_shrink = 0}, row), value, color);
}
auto litres(double volume) -> std::string { return fmt::format("{:.1f} L", volume * 1000); }
auto kilograms(double mass) -> std::string { return fmt::format("{:.1f} kg", mass); }

// Each storage part of a vessel whose centre is within the character's reach.
auto for_each_storage_in_reach(const vessel_snapshot& snapshot, glm::dvec3 position, auto visit) -> void {
    for (const auto& vessel : snapshot.vessels)
        if (vessel.posed)
            for (const auto& part : vessel.posed->parts)
                if (!part_inventory_definitions(part.kind).empty() && glm::length(vessel.position + glm::dvec3{vessel.rotation * part.position} - position) <= character_walker_capabilities_of().inventory_reach)
                    visit(vessel, part);
}

// Items of a kind that are not container items, nested ones included, as crafting takes them.
auto provides(std::span<const item_module> modules, crafting_environment environment) -> bool {
    return std::ranges::any_of(modules, [&](const item_module& module) {
        const auto* p_environment = std::get_if<crafting_environment_module>(&module);
        return p_environment && p_environment->environment.index == environment;
    });
}
auto holds_environment(const std::vector<inventory_instance>& inventories, crafting_environment environment) -> bool {
    return std::ranges::any_of(inventories, [&](const inventory_instance& inventory) {
        return std::ranges::any_of(inventory.content, [&](const item_stack& stack) { return provides(item_definition_of(stack.kind).modules, environment) || holds_environment(stack.inventories, environment); });
    });
}
auto stacks_text(const std::vector<recipe_stack>& stacks) -> std::string {
    std::string out;
    for (const auto& stack : stacks)
        out += fmt::format("{}{}", out.empty() ? "" : ", ", recipe_input_text(stack));
    return out.empty() ? "nothing" : out;
}

auto machine_state_of(const vessel_state& vessel, structure_part_id part) -> const crafting_machine_state* {
    const auto found = std::ranges::find(vessel.crafting_machines, part, &crafting_machine_state::part);
    return found != vessel.crafting_machines.end() ? &*found : nullptr;
}

auto item_label(const item_stack& stack, uint64_t tick, const world_engine_settings& engine) -> std::string {
    std::string label{item_definition_of(stack.kind).name};
    if (const auto batch = batch_text(stack); !batch.empty())
        label += " · " + batch;
    if (stack.traits.tick_expiry)
        label += *stack.traits.tick_expiry > tick ? fmt::format(" · {:.0f} s left", engine.ticks_to_seconds(*stack.traits.tick_expiry - tick)) : " · expired";
    return label;
}
}

auto inventory_window::prepare(dom_tree& tree, handle_dom_node parent, const vessel_snapshot& snapshot, const world_engine_settings& engine, player_id player, std::string_view status, bool wz_split, inspector_shared_state& inspector_shared, glm::vec2 extent, glm::vec2 pointer, dom_interaction_state& interaction) -> void {
    m_p_inspector_shared                                   = &inspector_shared;
    m_p_tree                                               = &tree;
    m_parent                                               = parent;
    m_tick                                                 = snapshot.tick;
    m_engine                                               = engine;
    m_wz_split                                             = wz_split;
    m_status                                               = status;
    const auto                                      walker = std::ranges::find(snapshot.character_walkers, player, &character_walker_state::player);
    std::vector<std::pair<container_ref, uint32_t>> signature;
    std::vector<std::optional<recipe_kind>>         recipe_signature;
    if (walker != snapshot.character_walkers.end()) {
        signature.emplace_back(container_ref{container_kind::character_walker, walker->id}, walker->inventory_revision);
        for_each_storage_in_reach(snapshot, walker->position, [&](const vessel_state& vessel, const structure_part& part) {
            signature.emplace_back(container_ref{container_kind::vessel_part, vessel.id, part.id}, vessel.inventory_revision);
            const auto* p_machine = machine_state_of(vessel, part.id);
            recipe_signature.push_back(p_machine ? std::optional{p_machine->recipe} : std::nullopt);
        });
    }
    if (reveal) {
        m_selected         = inventory_address{*std::exchange(reveal, std::nullopt), 0};
        m_wz_recipes_shown = false;
        m_wz_dirty         = true;
    }
    if (!tree.get(m_window.frame()))
        m_window.raise();
    std::array<std::optional<held_item>, 2> held{};
    if (walker != snapshot.character_walkers.end())
        held = {walker->held_main_hand, walker->held_off_hand};
    if (signature != m_signature || recipe_signature != m_recipe_signature || held != m_held_signature || !tree.get(m_window.frame()))
        m_wz_dirty = true;
    if (m_window.bounds.size == glm::vec2{}) {
        m_window.bounds = {
            {std::max(16.0f, extent.x - 660), 120            },
            {640,            std::min(440.0f, extent.y - 160)}
        };
        m_window.minimum = {480, 260};
    }
    if (!interaction.wz_dragging()) {
        m_window.cancel_drag();
        m_drag.reset();
    }
    if (m_wz_dirty && !m_drag) {
        m_signature        = std::move(signature);
        m_recipe_signature = std::move(recipe_signature);
        m_held_signature   = held;
        m_walker           = walker != snapshot.character_walkers.end() ? walker->id : 0;
        m_p_snapshot       = std::make_shared<const vessel_snapshot>(snapshot);
        rebuild(parent, extent, interaction);
        m_wz_dirty = false;
    }

    if (auto* p_ghost = tree.get(m_ghost)) {
        const bool wz_shown                         = m_drag && m_drag->wz_moved;
        const auto count                            = m_drag ? (m_wz_split ? (m_drag->count + 1) / 2 : m_drag->count) : 0;
        p_ghost->style.position                     = pointer + glm::vec2{14, 8};
        p_ghost->style.background_color             = wz_shown ? ui_theme::k_title_bar : glm::vec4{};
        tree.get(p_ghost->v_children.front())->text = wz_shown ? m_drag->label + to_u32string(fmt::format(" × {}", count)) : U"";
    }
    if (auto* p_status = tree.get(m_status_text))
        p_status->text = to_u32string(m_status);
    if (auto* p_machine = tree.get(m_machine_text))
        p_machine->text = to_u32string(machine_status(snapshot));
    if (auto* p_split = tree.get(m_split_text))
        p_split->text = m_wz_split ? U"Dragging half stacks · out of the window drops" : U"Hold Shift to drag half · out of the window drops";
    m_window.layout(tree, extent);
}

auto inventory_window::hide(dom_tree& tree, dom_interaction_state& interaction) -> void {
    if (!tree.get(m_window.frame()))
        return;
    interaction.reset(tree);
    tree.destroy(m_window.frame());
    tree.destroy(m_ghost);
    m_window.cancel_drag();
    m_drag.reset();
    m_wz_dirty = true;
}

auto inventory_window::rebuild(handle_dom_node parent, glm::vec2 extent, dom_interaction_state& interaction) -> void {
    auto& tree = *m_p_tree;
    interaction.reset(tree);
    tree.destroy(m_window.frame());
    tree.destroy(m_ghost);
    m_window.cancel_drag();
    m_v_listed.clear();
    m_v_empty_parts.clear();
    m_v_targets.clear();
    m_window.create(tree, parent, U"Inventory", std::nullopt, {.on_close = [this] { open = false; }});
    tree.get(m_window.content())->scope = static_cast<int>(input::scope_id::inventory);
    m_ghost                             = tree.create_box({.position = glm::vec2{}, .padding_left = 6, .padding_right = 6, .padding_top = 2, .padding_bottom = 2, .depth_offset = floating_window::k_above_stack}, parent);
    tree.create_text(U"", {}, {}, m_ghost);

    const auto content  = dom_panel(tree, m_window.content(), {.flex_grow = 1});
    const auto snapshot = m_p_snapshot;
    const auto walker   = std::ranges::find(snapshot->character_walkers, m_walker, &character_walker_state::id);
    if (walker == snapshot->character_walkers.end() || !walker->inventories) {
        text(tree, content, "No character of yours in this session.", ui_theme::k_text_muted);
        m_window.layout(tree, extent);
        return;
    }

    const auto body = dom_row(tree, content, {.flex_grow = 1});
    m_tree_view.create(tree, body, {.width_mode = dom_size_mode::fixed, .width = k_tree_width, .flex_shrink = 0, .background_color = ui_theme::k_inset});
    list_container(fmt::format("Character {}", walker->id), {container_kind::character_walker, walker->id}, inventory_definitions_of(container_kind::character_walker), *walker->inventories, nullptr, false, 0, "", std::nullopt);
    for (const auto& [ref, revision] : m_signature) {
        if (ref.kind != container_kind::vessel_part)
            continue;
        const auto vessel = std::ranges::find(snapshot->vessels, ref.id, &vessel_state::id);
        if (vessel == snapshot->vessels.end() || !vessel->posed)
            continue;
        const auto part = std::ranges::lower_bound(vessel->posed->parts, ref.part, {}, &structure_part::id);
        if (part == vessel->posed->parts.end() || part->id != ref.part)
            continue;
        const auto  definitions = part_inventory_definitions(part->kind);
        const auto* p_held      = vessel->inventories ? find_part_inventories(*vessel->inventories, ref.part) : nullptr;
        list_container(fmt::format("{} {} of vessel {}", part_definition(part->kind).name, part->id, vessel->id), ref, definitions, p_held ? p_held->inventories : m_v_empty_parts.emplace_back(definitions.size()), nullptr, false, 0, "", std::nullopt);
    }
    if (!m_selected || std::ranges::find(m_v_listed, *m_selected, &listed_inventory::address) == m_v_listed.end())
        m_selected = m_v_listed.front().address;
    const auto content_shown = m_wz_recipes_shown ? std::nullopt : m_selected;
    if (std::exchange(m_content_shown, content_shown) != content_shown)
        m_content_view.scroll_to_top();
    for (const auto& target : m_v_targets)
        if (target.address == *m_selected && !m_wz_recipes_shown)
            tree.get(target.node)->style.background_color = ui_theme::k_selected;
    const auto crafting = tree.create_box({.padding_left = 6, .padding_right = 6, .padding_top = 6, .padding_bottom = 2, .highlight_color = ui_theme::k_hover, .background_color = m_wz_recipes_shown ? ui_theme::k_selected : glm::vec4{}}, m_tree_view.content());
    tree.create_text(U"Crafting", {.color = ui_theme::k_text, .warn_fractional_glyphs = true}, {}, crafting);
    tree.get(crafting)->key      = dom_key("inventory/crafting");
    tree.get(crafting)->on_click = [this] {
        m_wz_recipes_shown = true;
        m_wz_dirty         = true;
    };

    const auto pane = tree.create_box({.width_mode = dom_size_mode::fixed, .gap = ui_theme::k_gap, .flex_grow = 1}, body);
    if (m_wz_recipes_shown) {
        fill_recipes(pane, *walker);
        m_status_text = text(tree, content, "", ui_theme::k_info);
        m_split_text  = {};
        m_window.layout(tree, extent);
        return;
    }
    m_v_targets.push_back({pane, *m_selected});
    const auto& shown = *std::ranges::find(m_v_listed, *m_selected, &listed_inventory::address);
    fill_content(pane, shown);
    const auto quick = quick_items(inventory_definitions_of(container_kind::character_walker), *walker->inventories, {container_kind::character_walker, walker->id});
    m_content_view.create(tree, pane, {.flex_grow = 1});
    tree.get(m_content_view.content())->style.gap = 2;
    // Batches are listed where the first of their kind lies.
    std::vector<std::pair<uint32_t, uint32_t>> v_rows; // A stack, and how many batches its kind has here.
    const auto&                                stacks = shown.p_inventory->content;
    const auto                                 same   = [&](uint32_t a, uint32_t b) { return stacks[a].kind == stacks[b].kind && !stacks[a].id && !stacks[b].id; };
    for (uint32_t i = 0; i < stacks.size(); ++i) {
        bool wz_listed = false;
        for (uint32_t j = 0; j < i; ++j)
            wz_listed = wz_listed || same(i, j);
        if (wz_listed)
            continue;
        uint32_t batches{};
        for (uint32_t j = i; j < stacks.size(); ++j)
            batches += j == i || same(i, j);
        for (uint32_t j = i; j < stacks.size(); ++j)
            if (j == i || same(i, j))
                v_rows.emplace_back(j, batches);
    }
    for (size_t r = 0; r < v_rows.size(); ++r) {
        const auto [i, batches] = v_rows[r];
        const auto& stack       = stacks[i];
        const auto& definition  = item_definition_of(stack.kind);
        const bool  wz_unfolded = batches > 1 && std::ranges::contains(m_v_unfolded, stack.kind);
        if (batches > 1 && (!r || !same(i, v_rows[r - 1].first))) {
            uint32_t count{};
            double   volume{}, mass{};
            for (uint32_t b = 0; b < batches; ++b) {
                const auto& batch  = stacks[v_rows[r + b].first];
                count             += batch.count;
                volume            += item_volume(batch);
                mass              += item_mass(batch);
            }
            const auto header      = dom_row(tree, m_content_view.content(), {.padding_left = 4, .padding_right = 4, .padding_top = 2, .padding_bottom = 2, .highlight_color = ui_theme::k_hover});
            tree.get(header)->key  = dom_key(fmt::format("inventory/batches/{}/{}/{}/{}/{}", std::to_underlying(shown.address.container.kind), shown.address.container.id, shown.address.container.part, shown.address.index, stack.kind.value));
            const auto header_icon = tree.create_box({.width_mode = dom_size_mode::fixed, .width = k_icon_size, .padding_top = (ui_theme::k_glyph_height - k_icon_size) / 2, .flex_shrink = 0}, header);
            tree.create_box({.width_mode = dom_size_mode::fixed, .width = k_icon_size, .height_mode = dom_size_mode::fixed, .height = k_icon_size, .background_color = category_color(definition.category)}, header_icon);
            text(tree, tree.create_box({.width_mode = dom_size_mode::fixed, .flex_grow = 1}, header), fmt::format("{} · {} batches, click to {}", definition.name, batches, wz_unfolded ? "fold" : "list"));
            cell(tree, header, k_count_width, fmt::format("{}", count));
            cell(tree, header, k_volume_width, litres(volume));
            cell(tree, header, k_mass_width, kilograms(mass));
            make_draggable(header, {.source = shown.address, .kind = stack.kind, .count = count, .label = to_u32string(definition.name), .wz_kind = true});
            tree.get(header)->on_click = [this, kind = stack.kind] {
                if (m_drag && m_drag->wz_moved)
                    return;
                if (!std::erase(m_v_unfolded, kind))
                    m_v_unfolded.push_back(kind);
                m_wz_dirty = true;
            };
        }
        if (batches > 1 && !wz_unfolded)
            continue;
        const auto row     = dom_row(tree, m_content_view.content(), {.padding_left = batches > 1 ? 4 + k_indent : 4, .padding_right = 4, .padding_top = 2, .padding_bottom = 2, .highlight_color = ui_theme::k_hover});
        tree.get(row)->key = dom_key(fmt::format("inventory/stack/{}/{}/{}/{}/{}", std::to_underlying(shown.address.container.kind), shown.address.container.id, shown.address.container.part, shown.address.index, i));
        show_item_stack(tree, row, std::shared_ptr<const item_stack>(snapshot, &stack), *m_p_inspector_shared);
        const auto icon_box = tree.create_box({.width_mode = dom_size_mode::fixed, .width = k_icon_size, .padding_top = (ui_theme::k_glyph_height - k_icon_size) / 2, .flex_shrink = 0}, row);
        tree.create_box({.width_mode = dom_size_mode::fixed, .width = k_icon_size, .height_mode = dom_size_mode::fixed, .height = k_icon_size, .background_color = category_color(definition.category)}, icon_box);
        auto label = item_label(stack, m_tick, m_engine);
        if (const auto found = std::ranges::find(quick, &stack, &quick_item::p_stack); found != quick.end()) {
            const held_item here{shown.address, stack.kind};
            const auto      number = found - quick.begin() + 1;
            label                  = (number <= 9 ? fmt::format("{} · ", number) : std::string{}) + label;
            if (walker->held_main_hand == here)
                label += held_stack(*walker->inventories, walker->id, here) && find_module<holdable_module>(definition)->grip == item_grip::two_hands ? " · in both hands" : " · in main hand";
            if (walker->held_off_hand == here)
                label += " · in off hand";
        }
        text(tree, tree.create_box({.width_mode = dom_size_mode::fixed, .flex_grow = 1}, row), wz_container(stack.kind) ? label + " ›" : label);
        cell(tree, row, k_count_width, fmt::format("{}", stack.count));
        cell(tree, row, k_volume_width, litres(item_volume(stack)));
        cell(tree, row, k_mass_width, kilograms(item_mass(stack)));
        make_draggable(row, {.source = shown.address, .stack = i, .kind = stack.kind, .count = stack.count, .id = stack.id, .label = to_u32string(definition.name)});
        if (wz_container(stack.kind)) {
            const inventory_address inside{
                {container_kind::item, stack.id},
                0
            };
            tree.get(row)->on_click = [this, inside] {
                if (m_drag && m_drag->wz_moved)
                    return;
                m_selected         = inside;
                m_wz_recipes_shown = false;
                m_wz_dirty         = true;
            };
            if (stack.inventories.size() == 1)
                m_v_targets.push_back({row, inside});
        }
    }
    if (shown.p_inventory->content.empty())
        text(tree, m_content_view.content(), "Empty", ui_theme::k_text_muted);
    fill_machine(shown.address);

    const auto carried = inventories_mass(*walker->inventories);
    const auto footer  = dom_row(tree, content);
    text(tree, tree.create_box({.width_mode = dom_size_mode::fixed, .flex_grow = 1}, footer), fmt::format("Character {} · carrying {}", kilograms(actor_definition_of(container_kind::character_walker).mass + carried), kilograms(carried)), ui_theme::k_text_muted);
    m_split_text  = fitted(tree, footer, "Hold Shift to drag half · out of the window drops", ui_theme::k_text_muted);
    // On its own line: squeezed into the footer, a refusal wrapped a few letters to a line.
    m_status_text = text(tree, content, "", ui_theme::k_info);
    m_window.layout(tree, extent);
}

auto inventory_window::list_container(std::string label, container_ref ref, std::span<const inventory_definition> definitions, const std::vector<inventory_instance>& inventories, const item_stack* p_owner, bool wz_counted, size_t depth, const std::string& path, const std::optional<dragged_stack>& dragged, const std::string& slot) -> void {
    const bool wz_packed = p_owner && wz_counted && wz_flexible(p_owner->kind) && wz_empty(*p_owner);
    const auto here      = path.empty() ? label : path + " › " + label;
    const auto list_one  = [&](size_t index, std::string_view name, size_t row_depth) {
        const inventory_address address{ref, static_cast<uint8_t>(index)};
        m_v_listed.push_back({address, &inventories[index], &definitions[index], name.empty() ? here : here + " › " + std::string{name}, wz_packed});
        const auto  inner   = m_v_listed.back().path;
        const auto& content = inventories[index].content;
        auto        title   = (name.empty() ? slot + label : std::string{name});
        // A slot for one item shares its row with what it holds: a container's rows take the
        // slot's name in front, anything else follows it.
        if (definitions[index].item_limit == 1 && content.size() == 1) {
            const auto& stack      = content.front();
            const auto& definition = item_definition_of(stack.kind);
            if (stack.id && !definition.inventories.empty()) {
                list_container(std::string{definition.name}, {container_kind::item, stack.id}, definition.inventories, stack.inventories, &stack, !definitions[index].wz_worn, row_depth, inner, dragged_stack{.source = address, .stack = 0, .kind = stack.kind, .count = stack.count, .id = stack.id, .label = to_u32string(definition.name)}, title + " · ");
                return;
            }
            title += fmt::format(" · {}", definition.name);
        }
        add_tree_row(to_u32string(title), row_depth, address, name.empty() ? dragged : std::nullopt);
        for (uint32_t i = 0; i < content.size(); ++i) {
            const auto& stack = content[i];
            if (!stack.id)
                continue;
            const auto& definition = item_definition_of(stack.kind);
            list_container(std::string{definition.name}, {container_kind::item, stack.id}, definition.inventories, stack.inventories, &stack, !definitions[index].wz_worn, row_depth + 1, inner, dragged_stack{.source = address, .stack = i, .kind = stack.kind, .count = stack.count, .id = stack.id, .label = to_u32string(definition.name)});
        }
    };
    if (definitions.size() == 1) {
        list_one(0, {}, depth);
        return;
    }
    add_tree_row(to_u32string(slot + label), depth, std::nullopt, dragged);
    for (size_t i = 0; i < definitions.size() && i < inventories.size(); ++i)
        list_one(i, definitions[i].name, depth + 1);
}

auto inventory_window::add_tree_row(std::u32string label, size_t depth, std::optional<inventory_address> address, const std::optional<dragged_stack>& dragged) -> void {
    auto&      tree = *m_p_tree;
    const auto row  = tree.create_box({.padding_left = 6 + k_indent * depth, .padding_right = 6, .padding_top = 2, .padding_bottom = 2, .highlight_color = address || dragged ? ui_theme::k_hover : glm::vec4{}}, m_tree_view.content());
    tree.create_text(std::move(label), {.color = address ? ui_theme::k_text : ui_theme::k_text_muted, .warn_fractional_glyphs = true}, {}, row);
    if (dragged)
        make_draggable(row, *dragged);
    if (!address)
        return;
    tree.get(row)->on_click = [this, chosen = *address] {
        if (m_drag && m_drag->wz_moved)
            return;
        m_selected         = chosen;
        m_wz_recipes_shown = false;
        m_wz_dirty         = true;
    };
    m_v_targets.push_back({row, *address});
}

auto inventory_window::make_draggable(handle_dom_node node, dragged_stack dragged) -> void {
    auto& target         = *m_p_tree->get(node);
    target.on_drag_start = [this, dragged = std::move(dragged)](glm::vec2 point) mutable {
        dragged.start = point;
        m_drag        = dragged;
    };
    target.on_drag_move = [this](glm::vec2 point, glm::vec2) {
        if (m_drag)
            m_drag->wz_moved |= glm::length(point - m_drag->start) > k_drag_slop;
    };
    target.on_drag_end = [this](glm::vec2 point) {
        if (m_drag && m_drag->wz_moved)
            drop(point);
        m_drag.reset();
    };
}

auto inventory_window::fill_content(handle_dom_node pane, const listed_inventory& shown) -> void {
    auto&       tree       = *m_p_tree;
    const auto& definition = *shown.p_definition;
    text(tree, pane, shown.path);
    if (definition.wz_worn) {
        text(tree, pane, fmt::format("Worn · holds {} item{}", definition.item_limit, definition.item_limit == 1 ? "" : "s"), ui_theme::k_text_muted);
    } else {
        const auto used  = inventory_volume(*shown.p_inventory);
        const auto ratio = static_cast<float>(std::clamp(used / definition.capacity_volume, 0.0, 1.0));
        const auto line  = dom_row(tree, pane);
        const auto bar   = tree.create_box({.height_mode = dom_size_mode::fixed, .height = 8, .stack_direction = dom_stack_direction::row, .background_color = ui_theme::k_inset},
                                           tree.create_box({.width_mode = dom_size_mode::fixed, .padding_top = (ui_theme::k_glyph_height - 8) / 2, .flex_grow = 1}, line));
        tree.create_box({.width_mode = dom_size_mode::fixed, .flex_grow = ratio, .background_color = ratio > 0.9f ? ui_theme::k_accent : ui_theme::k_selected}, bar);
        tree.create_box({.width_mode = dom_size_mode::fixed, .flex_grow = 1 - ratio}, bar);
        fitted(tree, line, fmt::format("{} / {}", litres(used), litres(definition.capacity_volume)), ui_theme::k_text_muted);
    }
    if (shown.wz_packed)
        text(tree, pane, "Folded. Take it out of its container to fill it.", ui_theme::k_accent);
    const auto header = dom_row(tree, pane, {.padding_left = 4 + k_icon_size + ui_theme::k_gap, .padding_right = 4 + ui_theme::k_gap + ui_theme::k_scroll_width});
    text(tree, tree.create_box({.width_mode = dom_size_mode::fixed, .flex_grow = 1}, header), "Name", ui_theme::k_text_muted);
    cell(tree, header, k_count_width, "Qty", ui_theme::k_text_muted);
    cell(tree, header, k_volume_width, "Volume", ui_theme::k_text_muted);
    cell(tree, header, k_mass_width, "Mass", ui_theme::k_text_muted);
}

auto inventory_window::fill_machine(const inventory_address& shown) -> void {
    m_machine_text    = {};
    const auto vessel = std::ranges::find(m_p_snapshot->vessels, shown.container.id, &vessel_state::id);
    if (shown.container.kind != container_kind::vessel_part || vessel == m_p_snapshot->vessels.end() || !vessel->layout)
        return;
    const auto  part      = std::ranges::find(vessel->layout->parts, shown.container.part, &structure_part::id);
    const auto* p_machine = part != vessel->layout->parts.end() ? find_module<crafting_machine_module>(part_definition(part->kind)) : nullptr;
    if (!p_machine)
        return;
    auto&       tree    = *m_p_tree;
    const auto  content = m_content_view.content();
    const auto* p_state = machine_state_of(*vessel, part->id);
    text(tree, content, "Recipes: takes from Staging, puts into Output", ui_theme::k_text_muted, {.padding_top = ui_theme::k_gap});
    m_machine_text      = text(tree, content, "", ui_theme::k_info);
    const auto& recipes = game_content().recipes;
    for (uint16_t r = 0; r < recipes.size(); ++r) {
        const auto& recipe = recipes[r];
        if (recipe.environment.index != p_machine->environment.index)
            continue;
        const bool wz_chosen = p_state && p_state->recipe == recipe_kind{r};
        const auto row       = dom_row(tree, content, {.padding_left = 4, .padding_right = 4, .padding_top = 2, .padding_bottom = 2});
        tree.get(row)->key   = dom_key(fmt::format("inventory/machine_recipe/{}", recipe.id));
        const auto details   = tree.create_box({.width_mode = dom_size_mode::fixed, .flex_grow = 1}, row);
        text(tree, details, fmt::format("{} → {}", stacks_text(recipe.inputs), stacks_text(recipe.outputs)));
        text(tree, details, fmt::format("{:.1f} kJ", recipe.work / 1000), ui_theme::k_text_muted);
        dom_button(tree, row, {.label = wz_chosen ? U"Stop" : U"Make", .on_click = [this, ref = shown.container, chosen = wz_chosen ? std::nullopt : std::optional{recipe_kind{r}}] { requests.push_back(set_machine_recipe_command{.character = m_walker, .vessel = ref.id, .part = ref.part, .recipe = chosen}); }}, dom_fit());
    }
}

auto inventory_window::machine_status(const vessel_snapshot& snapshot) const -> std::string {
    if (!m_selected)
        return {};
    const auto vessel = std::ranges::find(snapshot.vessels, m_selected->container.id, &vessel_state::id);
    if (vessel == snapshot.vessels.end() || !vessel->layout)
        return {};
    const auto  part    = std::ranges::find(vessel->layout->parts, m_selected->container.part, &structure_part::id);
    const auto* p_state = machine_state_of(*vessel, m_selected->container.part);
    if (part == vessel->layout->parts.end() || !p_state)
        return "Choose a recipe to make.";
    const auto&      recipe      = recipe_definition_of(p_state->recipe);
    const auto*      p_held      = vessel->inventories ? find_part_inventories(*vessel->inventories, part->id) : nullptr;
    auto             inventories = p_held ? p_held->inventories : std::vector<inventory_instance>(2);
    item_id          next_item{1};
    const auto       run       = run_machine_recipe(recipe, part->kind, inventories, next_item);
    const bool       wz_manned = std::ranges::any_of(snapshot.character_walkers, [&](const auto& walker) { return walker.seat_vessel == vessel->id && walker.seat_part == part->id; });
    std::string_view progress  = "working";
    if (run == machine_run::missing_inputs)
        progress = "needs more in Staging";
    else if (run == machine_run::output_full)
        progress = "Output is full";
    else if (!wz_manned)
        progress = "needs an operator at its handle";
    else if (rotor_speed(*vessel->layout, vessel->shafts, part->id).value_or(0) == 0)
        progress = "its shaft is still";
    return fmt::format("{} · {:.0f}% · {}", recipe.name, std::min(p_state->work / recipe.work, 1.0f) * 100, progress);
}

// Each recipe with what it takes and gives, and what keeps the character from crafting it now:
// its environment, or materials in the character's inventories and storage within reach. Room for
// the outputs is left to the authority, whose refusal shows in the footer.
auto inventory_window::fill_recipes(handle_dom_node pane, const character_walker_state& walker) -> void {
    auto&                                               tree = *m_p_tree;
    std::vector<const std::vector<inventory_instance>*> v_sources{walker.inventories.get()};
    for (const auto& [ref, revision] : m_signature) {
        if (ref.kind != container_kind::vessel_part)
            continue;
        const auto vessel = std::ranges::find(m_p_snapshot->vessels, ref.id, &vessel_state::id);
        if (vessel == m_p_snapshot->vessels.end() || !vessel->posed)
            continue;
        if (const auto part = std::ranges::find(vessel->posed->parts, ref.part, &structure_part::id); part == vessel->posed->parts.end() || !wz_shared_storage(part->kind))
            continue;
        if (vessel->inventories)
            if (const auto* p_held = find_part_inventories(*vessel->inventories, ref.part))
                v_sources.push_back(&p_held->inventories);
    }
    text(tree, pane, "Materials: what the character and storage within reach have / what it takes. What is made goes to the first place with room. Machines list their own recipes.", ui_theme::k_text_muted);
    m_content_view.create(tree, pane, {.flex_grow = 1});
    tree.get(m_content_view.content())->style.gap = 4;
    const auto& recipes                           = game_content().recipes;
    for (uint16_t r = 0; r < recipes.size(); ++r) {
        const auto& recipe = recipes[r];
        if (recipe.work > 0)
            continue;
        const auto environment = recipe.environment.index;
        bool       wz_present  = game_content().crafting_environments[environment.value].wz_always_available || holds_environment(*walker.inventories, environment);
        for (const auto& vessel : m_p_snapshot->vessels)
            if (vessel.posed)
                for (const auto& part : vessel.posed->parts)
                    if (!wz_present && glm::length(vessel.position + glm::dvec3{vessel.rotation * part.position} - walker.position) <= character_walker_capabilities_of().inventory_reach)
                        for (const auto& module : part_definition(part.kind).modules)
                            if (const auto* p_environment = std::get_if<crafting_environment_module>(&module); p_environment && p_environment->environment.index == environment)
                                wz_present = true;
        std::string materials;
        bool        wz_lacking = false;
        for (const auto& input : recipe.inputs) {
            const auto stock  = recipe_input_stock_of(input, v_sources);
            wz_lacking       |= !stock.missing.empty();
            materials        += fmt::format("{}{}", materials.empty() ? "" : " · ", stock.text);
        }
        const auto& place    = game_content().crafting_environments[environment.value];
        const bool  wz_built = wz_recipe_built_in_place(recipe);
        if (!wz_present)
            materials += fmt::format("{}needs {}", materials.empty() ? "" : " · ", place.name);
        const bool  wz_ready = !wz_built && wz_present && !wz_lacking;
        // The name says what is made unless it makes something else, or more than one.
        const auto& outputs  = recipe.outputs;
        const bool  wz_named = outputs.size() == 1 && outputs.front().count == 1 && recipe_stack_name(outputs.front()) == recipe.name;
        auto        title    = wz_named ? recipe.name : fmt::format("{} → {}", recipe.name, stacks_text(outputs));
        if (!place.wz_always_available)
            title += fmt::format(" · {}", place.name);
        const auto row     = dom_row(tree, m_content_view.content(), {.padding_left = 4, .padding_right = 4, .padding_top = 2, .padding_bottom = 2});
        tree.get(row)->key = dom_key(fmt::format("inventory/recipe/{}", recipe.id));
        const auto details = tree.create_box({.width_mode = dom_size_mode::fixed, .flex_grow = 1}, row);
        text(tree, details, title);
        text(tree, details, wz_built ? std::string{"Built in place in build mode, with counts for its smallest size"} : materials, wz_ready ? ui_theme::k_text_muted : ui_theme::k_accent);
        dom_button(tree, row, {.label = U"Craft", .on_click = [this, kind = recipe_kind{r}] { requests.push_back(craft_recipe_command{.character = m_walker, .recipe = kind}); }, .wz_enabled = wz_ready}, dom_fit());
    }
    if (recipes.empty())
        text(tree, m_content_view.content(), "This game has no recipes.", ui_theme::k_text_muted);
}

auto inventory_window::dragged_stacks() const -> std::vector<std::pair<uint32_t, uint32_t>> {
    auto left = m_wz_split ? (m_drag->count + 1) / 2 : m_drag->count;
    if (!m_drag->wz_kind)
        return {
            {m_drag->stack, left}
        };
    std::vector<std::pair<uint32_t, uint32_t>> v_stacks;
    const auto                                 listed = std::ranges::find(m_v_listed, m_drag->source, &listed_inventory::address);
    if (listed == m_v_listed.end())
        return v_stacks;
    const auto& content = listed->p_inventory->content;
    for (auto i = static_cast<uint32_t>(content.size()); i-- > 0 && left;)
        if (content[i].kind == m_drag->kind && !content[i].id) {
            v_stacks.emplace_back(i, std::min(left, content[i].count));
            left -= v_stacks.back().second;
        }
    return v_stacks;
}

auto inventory_window::drop(glm::vec2 point) -> void {
    auto&      tree = *m_p_tree;
    const auto hit  = hit_test(tree, tree.root(), point);
    if (!hit.wz_valid() || hit == tree.root() || hit == m_parent) {
        for (const auto [stack, count] : dragged_stacks())
            requests.push_back(drop_item_command{.character = m_walker, .source = m_drag->source, .stack = stack, .kind = m_drag->kind, .count = count});
        return;
    }
    for (auto node = hit; node.wz_valid(); node = tree.get(node)->parent) {
        const auto target = std::ranges::find(m_v_targets, node, &drop_target::node);
        if (target == m_v_targets.end())
            continue;
        const bool wz_itself = m_drag->id && target->address.container == container_ref{container_kind::item, m_drag->id};
        if (target->address != m_drag->source && !wz_itself)
            for (const auto [stack, count] : dragged_stacks())
                requests.push_back(move_item_command{.character = m_walker, .source = m_drag->source, .stack = stack, .kind = m_drag->kind, .count = count, .destination = target->address});
        return;
    }
}
