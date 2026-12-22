#include "ui/data_patch_choices.hpp"
#include "ui/dom_widgets.hpp"
#include "utils/utf8.hpp"
#include <fmt/format.h>

auto refresh_data_patch_choices(std::vector<data_patch_choice>& choices) -> std::string {
    std::string              problem;
    std::vector<std::string> found;
    try {
        found = available_data_patches();
    } catch (const std::exception& error) {
        problem = error.what();
    }
    std::erase_if(choices, [&](const auto& choice) { return !choice.created && !std::ranges::contains(found, choice.id); });
    for (const auto& id : found)
        if (!std::ranges::contains(choices, id, &data_patch_choice::id))
            choices.push_back({.id = id, .wz_load = id == k_root_data_patch});
    const auto root = std::ranges::find(choices, k_root_data_patch, &data_patch_choice::id);
    if (root == choices.end())
        return fmt::format("No data directory holds the data patch {}.", k_root_data_patch);
    std::rotate(choices.begin(), root, root + 1);
    choices.front().wz_load = true;
    return problem;
}

auto add_data_patch_choice_rows(dom_tree& tree, handle_dom_node parent, std::vector<data_patch_choice>& choices, bool wz_edit_column, std::function<void()> on_change) -> void {
    const auto add_button = [&](handle_dom_node row, std::string_view label, bool wz_selected, std::string_view key, std::function<void()> on_click, bool wz_enabled = true) {
        const auto node     = dom_button(tree, row, {.label = to_u32string(label), .on_click = [on_click = std::move(on_click), on_change] { on_click(); on_change(); }, .wz_selected = wz_selected, .wz_enabled = wz_enabled}, dom_fit());
        tree.get(node)->key = dom_key(key);
    };
    auto* p_choices = &choices;
    for (size_t i = 0; i < choices.size(); ++i) {
        const auto& choice  = choices[i];
        const bool  wz_root = i == 0 && choice.id == k_root_data_patch;
        const auto  row     = dom_row(tree, parent);
        add_button(row, "Load", choice.wz_load, fmt::format("load/{}", choice.id), [p_choices, i] {
            auto& chosen   = (*p_choices)[i];
            chosen.wz_load = !chosen.wz_load;
            chosen.wz_edit = chosen.wz_edit && chosen.wz_load; }, !wz_root);
        if (wz_edit_column)
            add_button(row, "Edit", choice.wz_edit, fmt::format("edit/{}", choice.id), [p_choices, i] {
                auto& chosen   = (*p_choices)[i];
                chosen.wz_edit = !chosen.wz_edit;
                chosen.wz_load = chosen.wz_load || chosen.wz_edit;
            });
        add_button(row, "Up", false, fmt::format("up/{}", choice.id), [p_choices, i] { std::swap((*p_choices)[i], (*p_choices)[i - 1]); }, i > 1);
        add_button(row, "Down", false, fmt::format("down/{}", choice.id), [p_choices, i] { std::swap((*p_choices)[i], (*p_choices)[i + 1]); }, !wz_root && i + 1 < choices.size());
        dom_caption(tree, row, choice.created ? choice.id + " (new)" : choice.id, choice.wz_load ? ui_theme::k_text : ui_theme::k_text_muted);
    }
}

auto chosen_load_order(std::span<const data_patch_choice> choices) -> std::vector<std::string> {
    std::vector<std::string> order;
    for (const auto& choice : choices)
        if (choice.wz_load)
            order.push_back(choice.id);
    return order;
}
