#include "ui/interaction_panel.hpp"
#include "ui/dom_layout.hpp"
#include "ui/ui_theme.hpp"
#include "utils/utf8.hpp"
#include <fmt/format.h>

auto interaction_panel::prepare(dom_tree& tree, handle_dom_node parent, const std::vector<interaction_option>& options, std::optional<size_t> selected, glm::vec2 extent) -> void {
    if (options.empty()) {
        hide(tree);
        return;
    }
    std::string shown = fmt::format("{}", selected.value_or(SIZE_MAX));
    for (const auto& option : options)
        shown += fmt::format("\n{}\t{}\t{}\t{}", option.key, option.object, option.label, option.action.index());
    if (!tree.get(m_root) || shown != m_shown) {
        hide(tree);
        m_root              = tree.create_box({.position = glm::vec2{}, .width_mode = dom_size_mode::fixed, .width = k_object_width + k_column_gap + k_label_width, .gap = 2, .wz_pointer_transparent = true}, parent);
        const auto color_of = [&](size_t i) { return i == selected ? k_picked : std::holds_alternative<std::monostate>(options[i].action) ? ui_theme::k_text_muted
                                                                                                                                          : ui_theme::k_text; };
        // One row per object, so a name wrapping onto a second line leaves its interactions together.
        for (size_t first = 0; first < options.size();) {
            size_t end = first + 1;
            while (end < options.size() && options[end].key == options[first].key)
                ++end;
            const auto row    = tree.create_box({.stack_direction = dom_stack_direction::row, .gap = k_column_gap}, m_root);
            const auto object = tree.create_box({.width_mode = dom_size_mode::fixed, .width = k_object_width}, row);
            const auto labels = tree.create_box({.width_mode = dom_size_mode::fixed, .width = k_label_width, .gap = 2}, row);
            tree.create_text(to_u32string(options[first].object), {.color = selected >= first && selected < end ? k_picked : color_of(first)}, {}, object);
            for (size_t i = first; i < end; ++i)
                tree.create_text(to_u32string(options[i].label), {.color = color_of(i)}, {}, labels);
            first = end;
        }
        // Centred on its own height once laid out, so a rebuilt panel, still without a size, is
        // never drawn a frame out of place.
        tree.get(m_root)->on_layout = [&tree, root = m_root] { dom_layout_detail::shift_subtree(tree, root, {0, -tree.get(root)->computed_size.y * 0.5f}); };
        m_shown                     = std::move(shown);
    }
    tree.get(m_root)->style.position = glm::vec2{extent.x * 0.5f + k_offset, extent.y * 0.5f};
}

auto interaction_panel::hide(dom_tree& tree) -> void {
    if (tree.get(m_root))
        tree.destroy(m_root);
    m_root = {};
    m_shown.clear();
}
