#pragma once
#include "gameplay/crafting.hpp"

// The alloy its metal is, such as "White bronze"; empty without metal.
auto metal_text(const mixture_composition& composition) -> std::string;
auto qualities_text(const item_qualities& qualities) -> std::string;
// What sets a batch apart from others of its kind, in a few words; empty when nothing does.
auto batch_text(const item_stack& stack) -> std::string;
auto recipe_input_text(const recipe_stack& input, double scale = 1) -> std::string;
struct recipe_input_stock {
    std::string text; // What is there of what it takes.
    std::string missing;
};
auto recipe_input_stock_of(const recipe_stack& input, std::span<const std::vector<inventory_instance>* const> sources, double scale = 1) -> recipe_input_stock;
