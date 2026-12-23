#pragma once

#include "ui/dom_interaction.hpp"
#include "ui/floating_window.hpp"

using dom_tooltip_build = std::function<void(dom_tree& tree, handle_dom_node box)>;

// A tooltip from outside the tree, such as an object in the world view. Its build is called only
// inside the update it is offered to, and it cannot be pinned.
struct dom_tooltip_source {
    std::uint64_t     identity{}; // The same identity keeps the shown tooltip.
    dom_tooltip_build build;
};

// Resting the pointer on a node with a tooltip, or on an offered source, shows the tooltip near
// the pointer, transparent to it. The pin action turns a node's tooltip into a layer that takes the
// pointer, and the layer's own nodes may have tooltips to pin in turn. A press inside a layer
// closes the layers above it; a press outside every layer closes them all. A layer also closes
// when its node is gone and no node with the node's key replaced it. While a layer is pinned, a
// backdrop behind the UI takes the pointer from the world view.
class dom_tooltip_host {
public:
    static constexpr float  k_delay_seconds    = 0.45f;
    static constexpr float  k_max_width        = 420;
    static constexpr size_t k_max_pinned       = 5; // Keeps every layer inside the UI depth range.
    static constexpr float  k_layer_depth      = floating_window::k_above_stack + 16;
    static constexpr float  k_layer_depth_step = 16;

    // After the interaction update, which supplies the hovered node. Returns whether nodes were
    // added or removed, so the tree needs another layout before drawing.
    auto update(dom_tree& tree, glm::vec2 viewport, float dt, input::controls& input, const dom_interaction_state& interaction, const dom_tooltip_source* p_offered) -> bool;

private:
    struct layer {
        handle_dom_node box, origin;
        std::uint64_t   origin_key{};
    };
    struct candidate {
        handle_dom_node          origin;
        std::uint64_t            identity{};
        const dom_tooltip_build* p_build{};
        bool                     wz_offered{};
    };

    auto forget(bool wz_destroy) -> void;
    auto find_candidate(handle_dom_node hovered, const dom_interaction_state& interaction, const dom_tooltip_source* p_offered) const -> candidate;
    auto layers_holding(handle_dom_node node) const -> size_t;
    auto pin_hint(const input::controls& input, const candidate& found) const -> std::string;
    auto close_from(size_t first) -> bool;
    auto hide_transient() -> bool;
    auto update_backdrop() -> bool;
    auto show(dom_tooltip_build build, size_t depth_index, bool wz_pinned, std::string_view hint, glm::vec2 anchor) -> handle_dom_node;
    auto keep_inside(handle_dom_node box, glm::vec2 anchor) -> void;

    dom_tree*          m_p_tree{};
    std::uint32_t      m_tree_serial{};
    glm::vec2          m_viewport{}, m_pointer{}, m_transient_anchor{};
    std::vector<layer> m_v_pinned;
    handle_dom_node    m_transient, m_transient_origin, m_backdrop;
    std::uint64_t      m_transient_identity{};
    bool               m_wz_transient_offered{};
    float              m_rest_seconds{};
};
