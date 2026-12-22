#pragma once

#include "gameplay/data_patch.hpp"
#include "ui/dom_node.hpp"
#include <functional>
#include <optional>
#include <span>

// A data patch offered for a load order, in the game data editor and in New World.
struct data_patch_choice {
    std::string               id;
    bool                      wz_load{}, wz_edit{};
    std::optional<data_patch> created; // Created in the editor and not written yet.
};

// Matches the choices to the data patches on disk: keeps their order, appends new ones, drops
// vanished ones not created in memory, and puts the root first and loaded. Returns a problem, empty
// if none.
auto refresh_data_patch_choices(std::vector<data_patch_choice>& choices) -> std::string;
// A row per choice with Load, Edit when wz_edit_column, Up and Down; on_change follows each click.
// The choices must outlive the rows.
auto add_data_patch_choice_rows(dom_tree& tree, handle_dom_node parent, std::vector<data_patch_choice>& choices, bool wz_edit_column, std::function<void()> on_change) -> void;
auto chosen_load_order(std::span<const data_patch_choice> choices) -> std::vector<std::string>;
