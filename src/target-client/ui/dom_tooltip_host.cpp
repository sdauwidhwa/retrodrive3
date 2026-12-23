#include "ui/dom_tooltip_host.hpp"
#include "ui/dom_layout.hpp"
#include "utils/utf8.hpp"
#include <fmt/format.h>

namespace {
constexpr glm::vec2 k_pointer_offset{14, 18};
constexpr float     k_padding = 6;

auto find_keyed(const dom_tree& tree, handle_dom_node handle, std::uint64_t key) -> handle_dom_node {
    const dom_node* p_node = tree.get(handle);
    if (!p_node)
        return {};
    if (p_node->key == key && p_node->tooltip)
        return handle;
    for (const auto child : p_node->v_children)
        if (const auto found = find_keyed(tree, child, key); found.wz_valid())
            return found;
    return {};
}
}

auto dom_tooltip_host::update(dom_tree& tree, glm::vec2 viewport, float dt, input::controls& input, const dom_interaction_state& interaction, const dom_tooltip_source* p_offered) -> bool {
    bool wz_changed = false;
    if (&tree != m_p_tree || tree.serial() != m_tree_serial) {
        forget(m_p_tree && m_p_tree->serial() == m_tree_serial);
        m_p_tree      = &tree;
        m_tree_serial = tree.serial();
    }
    m_viewport = viewport;
    m_pointer  = input.mouse_position();

    for (size_t i = 0; i < m_v_pinned.size(); ++i) {
        auto& pinned = m_v_pinned[i];
        if (tree.get(pinned.box) && !tree.get(pinned.origin) && pinned.origin_key)
            pinned.origin = find_keyed(tree, tree.root(), pinned.origin_key);
        if (!tree.get(pinned.box) || !tree.get(pinned.origin)) {
            wz_changed |= close_from(i);
            break;
        }
    }

    const auto hovered = interaction.hovered(tree);
    if (input.started(input::act::ui_press)) {
        wz_changed     |= close_from(layers_holding(hovered));
        wz_changed     |= hide_transient();
        m_rest_seconds  = 0;
    }
    if (input.fired(input::act::ui_pin_tooltip)) {
        const auto found  = find_candidate(hovered, interaction, nullptr);
        const auto kept   = layers_holding(found.p_build ? found.origin : hovered);
        wz_changed       |= close_from(kept);
        if (found.p_build && kept < k_max_pinned) {
            const auto anchor = tree.get(m_transient) && m_transient_origin == found.origin ? m_transient_anchor : m_pointer;
            const auto key    = tree.get(found.origin)->key;
            auto       build  = *found.p_build;
            hide_transient();
            m_v_pinned.push_back({.box = show(std::move(build), kept, true, {}, anchor), .origin = found.origin, .origin_key = key});
            wz_changed = true;
        }
    }
    wz_changed |= update_backdrop();

    const auto found = find_candidate(hovered, interaction, p_offered);
    if (found.identity != m_transient_identity || found.wz_offered != m_wz_transient_offered) {
        wz_changed             |= hide_transient();
        m_transient_identity    = found.identity;
        m_wz_transient_offered  = found.wz_offered;
        m_rest_seconds          = 0;
    } else if (tree.get(m_transient) && !found.wz_offered && found.origin != m_transient_origin) {
        hide_transient();
        m_transient = show(*found.p_build, m_v_pinned.size(), false, pin_hint(input, found), m_transient_anchor);
        wz_changed  = true;
    }
    m_transient_origin = found.origin;
    if (found.p_build && !tree.get(m_transient) && (m_rest_seconds += dt) >= k_delay_seconds) {
        m_transient_anchor = m_pointer;
        m_transient        = show(*found.p_build, m_v_pinned.size(), false, pin_hint(input, found), m_pointer);
        wz_changed         = true;
    }
    return wz_changed;
}

auto dom_tooltip_host::forget(bool wz_destroy) -> void {
    if (wz_destroy) {
        for (const auto& pinned : m_v_pinned)
            m_p_tree->destroy(pinned.box);
        m_p_tree->destroy(m_transient);
        m_p_tree->destroy(m_backdrop);
    }
    m_v_pinned.clear();
    m_transient = m_transient_origin = m_backdrop = {};
    m_transient_identity                          = 0;
    m_wz_transient_offered                        = false;
    m_rest_seconds                                = 0;
}

auto dom_tooltip_host::find_candidate(handle_dom_node hovered, const dom_interaction_state& interaction, const dom_tooltip_source* p_offered) const -> candidate {
    if (interaction.wz_dragging())
        return {};
    const auto& tree = *m_p_tree;
    for (auto handle = hovered; const dom_node* p_node = tree.get(handle); handle = p_node->parent) {
        if (!p_node->tooltip)
            continue;
        if (std::ranges::any_of(m_v_pinned, [&](const layer& pinned) { return pinned.origin == handle; }))
            return {};
        return {.origin = handle, .identity = p_node->key ? p_node->key : dom_instance(tree, handle), .p_build = &p_node->tooltip};
    }
    if (p_offered && p_offered->build)
        return {.identity = p_offered->identity, .p_build = &p_offered->build, .wz_offered = true};
    return {};
}

auto dom_tooltip_host::layers_holding(handle_dom_node node) const -> size_t {
    for (auto handle = node; const dom_node* p_node = m_p_tree->get(handle); handle = p_node->parent)
        for (size_t i = 0; i < m_v_pinned.size(); ++i)
            if (m_v_pinned[i].box == handle)
                return i + 1;
    return 0;
}

auto dom_tooltip_host::pin_hint(const input::controls& input, const candidate& found) const -> std::string {
    const auto keys = input.keys_text(input::act::ui_pin_tooltip);
    if (found.wz_offered || keys.empty() || layers_holding(found.origin) >= k_max_pinned)
        return {};
    return fmt::format("{} to pin", keys);
}

auto dom_tooltip_host::close_from(size_t first) -> bool {
    if (first >= m_v_pinned.size())
        return false;
    for (size_t i = first; i < m_v_pinned.size(); ++i)
        m_p_tree->destroy(m_v_pinned[i].box);
    m_v_pinned.resize(first);
    return true;
}

auto dom_tooltip_host::hide_transient() -> bool {
    if (!m_p_tree->get(m_transient))
        return false;
    m_p_tree->destroy(m_transient);
    m_transient = {};
    return true;
}

// Behind every other node, it takes a press on the world view, which closes the layers.
auto dom_tooltip_host::update_backdrop() -> bool {
    auto& tree = *m_p_tree;
    if (m_v_pinned.empty()) {
        if (!tree.get(m_backdrop))
            return false;
        tree.destroy(m_backdrop);
        m_backdrop = {};
        return true;
    }
    if (dom_node* p_backdrop = tree.get(m_backdrop)) {
        p_backdrop->style.width  = m_viewport.x;
        p_backdrop->style.height = m_viewport.y;
        return false;
    }
    m_backdrop                     = tree.create_box({.position = glm::vec2{}, .width_mode = dom_size_mode::fixed, .width = m_viewport.x, .height_mode = dom_size_mode::fixed, .height = m_viewport.y, .depth_offset = -0.5f}, tree.root());
    tree.get(m_backdrop)->on_click = [] {};
    return true;
}

auto dom_tooltip_host::show(dom_tooltip_build build, size_t depth_index, bool wz_pinned, std::string_view hint, glm::vec2 anchor) -> handle_dom_node {
    auto&           tree   = *m_p_tree;
    const dom_node* p_root = tree.get(tree.root());
    if (!p_root)
        return {};
    const glm::vec2 origin = p_root->computed_position + glm::vec2{p_root->style.padding_left, p_root->style.padding_top};
    const auto      box    = tree.create_box({.position               = glm::round(anchor + k_pointer_offset - origin),
                                              .width_mode             = dom_size_mode::fit,
                                              .max_width              = k_max_width,
                                              .padding_left           = k_padding,
                                              .padding_right          = k_padding,
                                              .padding_top            = k_padding,
                                              .padding_bottom         = k_padding,
                                              .gap                    = 2,
                                              .background_color       = wz_pinned ? ui_theme::k_title_bar : ui_theme::k_panel,
                                              .wz_pointer_transparent = !wz_pinned,
                                              .depth_offset           = k_layer_depth + k_layer_depth_step * static_cast<float>(depth_index)},
                                             tree.root());
    build(tree, box);
    if (!hint.empty())
        tree.create_text(to_u32string(hint), {.color = ui_theme::k_text_muted}, {}, box);
    tree.get(box)->on_layout = [this, box, anchor] { keep_inside(box, anchor); };
    return box;
}

// Pushed back inside the viewport, above the pointer when there is no room below it.
auto dom_tooltip_host::keep_inside(handle_dom_node box, glm::vec2 anchor) -> void {
    auto&           tree  = *m_p_tree;
    const dom_node* p_box = tree.get(box);
    if (!p_box)
        return;
    const glm::vec2 size  = p_box->computed_size;
    glm::vec2       place = p_box->computed_position;
    if (place.x + size.x > m_viewport.x)
        place.x = std::max(0.0f, m_viewport.x - size.x);
    if (place.y + size.y > m_viewport.y)
        place.y = anchor.y - size.y - 4 >= 0 ? anchor.y - size.y - 4 : std::max(0.0f, m_viewport.y - size.y);
    dom_layout_detail::shift_subtree(tree, box, place - p_box->computed_position);
}
