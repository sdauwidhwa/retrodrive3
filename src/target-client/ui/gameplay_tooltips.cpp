#include "ui/gameplay_tooltips.hpp"
#include "ui/dom_widgets.hpp"
#include "utils/utf8.hpp"

auto category_color(item_category category) -> glm::vec4 {
    switch (category) {
    case item_category::back:
        return ui_theme::k_accent;
    case item_category::torso:
    case item_category::waist:
    case item_category::attachment:
        return ui_theme::k_selected;
    case item_category::held:
    case item_category::bulky:
        return ui_theme::k_accent;
    default:
        return ui_theme::k_info;
    }
}

namespace {
auto line(dom_tree& tree, handle_dom_node parent, std::string_view value, glm::vec4 color) -> void {
    tree.create_text(to_u32string(value), {.color = color}, {}, parent);
}

auto show_rows(dom_tree& tree, handle_dom_node box, std::string_view title, const std::vector<inspector_row>& rows, inspector_shared_state& shared) -> void {
    line(tree, box, title, ui_theme::k_text);
    for (const auto& row : rows) {
        const auto row_box = dom_row(tree, box, {.padding_left = 10.0f * row.depth, .highlight_color = row.p_stack ? ui_theme::k_hover : glm::vec4{}});
        tree.create_text(to_u32string(row.name), {.color = ui_theme::k_text_muted}, dom_fit(), row_box);
        tree.create_text(to_u32string(row.value), {.color = ui_theme::k_text}, {.width_mode = dom_size_mode::fit}, row_box);
        if (row.p_stack)
            show_item_stack(tree, row_box, row.p_stack, shared);
    }
    if (!shared.inspect_keys.empty())
        line(tree, box, fmt::format("{} to inspect", shared.inspect_keys), ui_theme::k_text_muted);
}

auto identity_of(const hovered_world_object& object) -> std::uint64_t {
    const auto [id, part] = std::visit(
        [](const auto& hovered) -> std::pair<std::uint64_t, std::uint64_t> {
            using hovered_type = std::decay_t<decltype(hovered)>;
            if constexpr (std::is_same_v<hovered_type, hovered_vessel_part>)
                return {hovered.vessel, hovered.part};
            else if constexpr (std::is_same_v<hovered_type, hovered_faction_monolith>)
                return {hovered.faction, 0};
            else
                return {hovered.character, 0};
        },
        object);
    return ((object.index() + 1) * 0x9E3779B97F4A7C15ull) ^ (id * 0xBF58476D1CE4E5B9ull) ^ part;
}

auto pin_set(inspector_shared_state& shared, const inspected_object& object) -> std::set<std::string> {
    const auto& pins = pins_of(shared.settings, object);
    return {pins.begin(), pins.end()};
}
}

auto item_stack_tooltip(std::shared_ptr<const item_stack> p_stack, inspector_shared_state& shared) -> dom_tooltip_build {
    return [p_stack = std::move(p_stack), &shared](dom_tree& tree, handle_dom_node box) {
        const auto     pins = pin_set(shared, inspected_item{p_stack->id});
        inspector_rows rows(shared.toggled, &pins);
        const auto     title = inspect_item_stack(rows, p_stack);
        show_rows(tree, box, title, rows.pinned_rows(), shared);
    };
}

auto show_item_stack(dom_tree& tree, handle_dom_node node, std::shared_ptr<const item_stack> p_stack, inspector_shared_state& shared) -> void {
    auto* p_node       = tree.get(node);
    p_node->on_inspect = [&shared, item = p_stack->id] { shared.requested = inspected_item{item}; };
    p_node->tooltip    = item_stack_tooltip(std::move(p_stack), shared);
}

auto world_object_tooltip(const client_state& client, uint64_t terrain_seed, const hovered_world_object& object, inspector_shared_state& shared) -> dom_tooltip_source {
    return {.identity = identity_of(object), .build = [&client, terrain_seed, &shared, target = std::visit([](const auto& value) -> inspected_object { return value; }, object)](dom_tree& tree, handle_dom_node box) {
                const auto     pins = pin_set(shared, target);
                inspector_rows rows(shared.toggled, &pins);
                if (const auto title = inspect_object(rows, client, terrain_seed, target))
                    show_rows(tree, box, *title, rows.pinned_rows(), shared);
            }};
}
