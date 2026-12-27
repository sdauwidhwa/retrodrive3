#pragma once

#include "gameplay/client_state.hpp"
#include "ui/dom_interaction.hpp"
#include "ui/dom_scroll_view.hpp"
#include "ui/dom_slider.hpp"
#include "ui/floating_window.hpp"

// Every part kind, then every connection kind, in palette order, for the client main thread: each catalog grouped by category,
// categories in the order they first appear. Slot keys 1 to 9 select the first nine.
auto                    build_palette_entries() -> const std::vector<build_palette_entry>&;
auto                    build_palette_entry_name(build_palette_entry entry) -> std::string_view;
// Entries past the last build slot key are chosen by clicking.
inline constexpr size_t k_build_slot_keys = 9;

// What the next part is placed with; keys change the same values.
struct build_options {
    build_palette_entry choice;
    std::vector<float>  parameters;
    glm::quat           rotation{1, 0, 0, 0};
    bool                wz_rigid{}, wz_centered{}, wz_fit{};
    auto                operator==(const build_options&) const -> bool = default;
};
// The key text of each build action the window names.
struct build_window_keys {
    std::vector<std::string> slots;
    std::string              pitch, yaw, roll, reset, center, fit, remove, attach;
    auto                     operator==(const build_window_keys&) const -> bool = default;
};

// Shown in build mode: the parts by category on the left; on the right the chosen part, every option
// it is placed with, and the keys that act on built parts.
class build_window {
public:
    bool                         open{true};
    std::optional<build_options> changed; // Taken by the host.

    auto prepare(dom_tree& tree, handle_dom_node parent, const graphics::unifont_atlas& atlas, const build_options& options, const build_window_keys& keys, glm::vec2 extent, dom_interaction_state& interaction) -> void;
    // Removes the window from the tree while closed.
    auto hide(dom_tree& tree, dom_interaction_state& interaction) -> void;
    auto window() const -> const floating_window& { return m_window; }

private:
    auto rebuild(dom_tree& tree, handle_dom_node parent, const graphics::unifont_atlas& atlas, glm::vec2 extent, dom_interaction_state& interaction) -> void;
    auto change(const std::function<void(build_options&)>& edit) -> void;

    floating_window              m_window;
    dom_scroll_view              m_list, m_details;
    std::optional<build_options> m_shown; // Without the rotation and parameters, which sliders follow.
    build_window_keys            m_keys;
    build_options                m_current;
    handle_dom_node              m_mass;
    std::vector<float>           m_mass_parameters;
    std::vector<dom_slider>      m_v_angles, m_v_parameters;
};
