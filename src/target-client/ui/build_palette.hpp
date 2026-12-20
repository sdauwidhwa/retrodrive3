#pragma once

#include "gameplay/structure.hpp"
#include "ui/dom_interaction.hpp"

// Part kinds in palette order; slot keys 1 to 9 select them.
inline constexpr std::array k_build_palette{part_kind::frame, part_kind::hull_section, part_kind::hull_bulkhead, part_kind::port_cover, part_kind::gas_envelope, part_kind::burner, part_kind::propeller_engine, part_kind::control_surface, part_kind::main_engine, part_kind::core_drill};
// Parts past the last build slot key are chosen by clicking.
inline constexpr size_t     k_build_slot_keys = 9;

// Shown in build mode beside the window buttons: parts by category, the selected one's details.
class build_palette {
public:
    std::optional<part_kind> chosen; // Clicked since the last prepare; taken by the host.

    auto prepare(dom_tree& tree, handle_dom_node parent, part_kind selected, std::span<const std::string> slot_keys, glm::vec2 position) -> void;
    auto hide(dom_tree& tree, dom_interaction_state& interaction) -> void;

private:
    handle_dom_node          m_panel;
    part_kind                m_shown{part_kind::count};
    std::vector<std::string> m_keys;
};

auto part_description(part_kind kind) -> std::string_view;
