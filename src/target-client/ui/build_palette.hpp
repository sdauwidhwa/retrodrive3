#pragma once

#include "gameplay/client_state.hpp"
#include "ui/dom_interaction.hpp"

// Every part kind, then every connection kind, in palette order, for the client main thread: each catalog grouped by category,
// categories in the order they first appear. Slot keys 1 to 9 select the first nine.
auto                    build_palette_entries() -> const std::vector<build_palette_entry>&;
auto                    build_palette_entry_name(build_palette_entry entry) -> std::string_view;
// Entries past the last build slot key are chosen by clicking.
inline constexpr size_t k_build_slot_keys = 9;

// Shown in build mode beside the window buttons: parts by category, the selected one's details.
class build_palette {
public:
    std::optional<build_palette_entry> chosen; // Clicked since the last prepare; taken by the host.

    auto prepare(dom_tree& tree, handle_dom_node parent, build_palette_entry selected, std::span<const std::string> slot_keys, glm::vec2 position) -> void;
    auto hide(dom_tree& tree, dom_interaction_state& interaction) -> void;

private:
    handle_dom_node                    m_panel;
    std::optional<build_palette_entry> m_shown;
    std::vector<std::string>           m_keys;
};
