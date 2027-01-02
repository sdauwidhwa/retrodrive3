#include "ui/marker_overlay.hpp"
#include "ui/canvas.hpp"
#include "ui/dom_layout.hpp"
#include "ui/ui_theme.hpp"
#include "utils/utf8.hpp"
#include <fmt/format.h>

namespace {
auto edge_symbol(glm::vec2 point, glm::vec2 extent) -> std::string_view {
    const auto from_centre = (point - extent * 0.5f) / extent;
    if (std::abs(from_centre.x) > std::abs(from_centre.y))
        return from_centre.x > 0 ? "▶" : "◀";
    return from_centre.y > 0 ? "▼" : "▲";
}

auto distance_text(double metres) -> std::string { return metres < 1000 ? fmt::format("{:.0f} m", metres) : fmt::format("{:.1f} km", metres / 1000); }
}

auto marker_overlay::prepare(dom_tree& tree, handle_dom_node parent, const client_state& client, glm::vec2 extent, const graphics::unifont_atlas& atlas) -> void {
    struct label {
        std::string symbol, text;
        glm::vec2   point;
        double      distance;
        bool        wz_asset;
    };
    std::vector<label> v_labels;
    if (extent.x > 0 && extent.y > 0)
        for (const auto& marker : world_markers(client)) {
            const auto projected = project_marker(client, extent, marker.position);
            // Only what the player marked is pointed to from outside the view.
            if (!projected.wz_in_view && !marker.wz_asset)
                continue;
            const auto distance = glm::distance(marker.position, client.camera.position);
            v_labels.push_back({std::string{projected.wz_in_view ? "◆" : edge_symbol(projected.point, extent)}, fmt::format("{} {}", marker.name, distance_text(distance)), projected.point, distance, marker.wz_asset});
        }
    std::ranges::stable_sort(v_labels, [](const label& a, const label& b) { return a.wz_asset != b.wz_asset ? a.wz_asset : a.distance < b.distance; });

    if (!tree.get(m_root)) {
        m_root = tree.create_box({.position = glm::vec2{}, .width_mode = dom_size_mode::fixed, .height_mode = dom_size_mode::fixed, .wz_clip = true, .wz_pointer_transparent = true}, parent);
        m_labels.clear();
    }
    tree.get(m_root)->style.width  = extent.x;
    tree.get(m_root)->style.height = extent.y;
    while (m_labels.size() < v_labels.size()) {
        m_labels.push_back(tree.create_box({.position = glm::vec2{}, .width_mode = dom_size_mode::fit}, m_root));
        tree.create_text(U"", {}, {}, m_labels.back());
    }
    for (; m_labels.size() > v_labels.size(); m_labels.pop_back())
        tree.destroy(m_labels.back());

    std::vector<ui_rect> v_taken;
    constexpr float      k_line = ui_theme::k_glyph_height;
    for (size_t i = 0; i < v_labels.size(); ++i) {
        const auto& value     = v_labels[i];
        auto&       box       = *tree.get(m_labels[i]);
        auto&       text      = *tree.get(box.v_children.front());
        const auto  symbol    = to_u32string(value.symbol);
        const auto  width_of  = [&](const std::u32string& shown) { text.text = shown; return dom_layout_detail::content_width(tree, box.v_children.front(), atlas); };
        const float half      = width_of(symbol) * 0.5f;
        text.text_style.color = value.wz_asset ? ui_theme::k_accent : ui_theme::k_info;
        // The symbol stays on the object, its text on the side with room.
        const float width     = width_of(symbol + U" " + to_u32string(value.text));
        ui_rect     bounds{
            value.point - glm::vec2{half,  k_line * 0.5f},
            {width, k_line       }
        };
        if (bounds.position.x + width > extent.x) {
            text.text         = to_u32string(value.text) + U" " + symbol;
            bounds.position.x = value.point.x + half - width;
        }
        // A label that would cover a nearer one keeps only its symbol.
        if (std::ranges::any_of(v_taken, [&](const ui_rect& other) { const auto shared = bounds.intersect(other).size; return shared.x > 0 && shared.y > 0; })) {
            text.text         = symbol;
            bounds.position.x = value.point.x - half;
        } else
            v_taken.push_back(bounds);
        box.style.position = glm::round(bounds.position);
    }
    layout_tree(tree, m_root, extent, atlas);
}

auto marker_overlay::hide(dom_tree& tree) -> void {
    if (tree.get(m_root))
        tree.destroy(m_root);
    m_root = {};
    m_labels.clear();
}
