#include "ui/build_palette.hpp"
#include "ui/canvas.hpp"
#include "ui/dom_widgets.hpp"

namespace {
constexpr float k_palette_width = 300;
}

auto part_description(part_kind kind) -> std::string_view {
    switch (kind) {
    case part_kind::frame:
        return "Solid block. Every vessel starts from one.";
    case part_kind::hull_section:
        return "Hollow, 3 x 2.5 x 3 m, room to walk inside. Open ends join other sections. Ports in both sides and the ceiling take covers, engines, surfaces and burners.";
    case part_kind::hull_bulkhead:
        return "Closes a hull end with a doorway. Another section can join its far face.";
    case part_kind::port_cover:
        return "Closes a hull port.";
    case part_kind::gas_envelope:
        return "Holds lifting gas. Buoyancy is not simulated yet.";
    case part_kind::burner:
        return "Fits a hull port, usually the ceiling. Heats envelope gas (not simulated yet). Operated from inside.";
    case part_kind::propeller_engine:
        return "Fits a hull port. Pushes along the hull while a character mans its lever and there is air. A quarter turn changes the direction.";
    case part_kind::control_surface:
        return "Fits a hull port. A quarter turn makes a rudder or an elevator. Forces are not simulated yet.";
    case part_kind::main_engine:
        return "Rocket. Works anywhere and needs no operator.";
    case part_kind::core_drill:
        return "Fits a hull port. While the vessel rests within 60 m of a buried core, it fills a cargo crate beside it with ore.";
    default:
        return {};
    }
}

auto build_palette::prepare(dom_tree& tree, handle_dom_node parent, part_kind selected, std::span<const std::string> slot_keys, glm::vec2 position) -> void {
    if (auto* p_panel = tree.get(m_panel); p_panel && m_shown == selected && std::ranges::equal(m_keys, slot_keys)) {
        p_panel->style.position = position;
        return;
    }
    tree.destroy(m_panel);
    m_shown = selected;
    m_keys.assign(slot_keys.begin(), slot_keys.end());
    m_panel = dom_panel(tree, parent, {.position = position, .width_mode = dom_size_mode::fixed, .width = k_palette_width, .background_color = ui_theme::k_panel});
    tree.create_text(U"Parts", {}, {}, m_panel);
    std::string_view category;
    for (size_t slot = 0; slot < k_build_palette.size(); ++slot) {
        const auto  kind       = k_build_palette[slot];
        const auto& definition = part_definition(kind);
        if (definition.category != category) {
            category = definition.category;
            tree.create_text(to_u32string(category), {.color = ui_theme::k_text_muted}, {}, m_panel);
        }
        const auto key = slot < m_keys.size() && !m_keys[slot].empty() ? m_keys[slot] : std::string{"-"};
        dom_button(tree, m_panel, {.label = to_u32string(fmt::format("{}  {}", key, definition.name)), .on_click = [this, kind] { chosen = kind; }, .wz_selected = kind == selected});
    }
    const auto& definition = part_definition(selected);
    tree.create_text(to_u32string(fmt::format("{}, {:.0f} kg", definition.name, part_mass(selected))), {}, {}, m_panel);
    tree.create_text(to_u32string(part_description(selected)), {.color = ui_theme::k_text_muted}, {}, m_panel);
}

auto build_palette::hide(dom_tree& tree, dom_interaction_state& interaction) -> void {
    if (!tree.get(m_panel))
        return;
    interaction.reset(tree);
    tree.destroy(m_panel);
    m_shown = part_kind::count;
}
