#pragma once

#include "input/keymap.hpp"
#include <filesystem>

// Player keymap settings as JSON. Only overridden actions are stored, so new default bindings reach
// existing players. Chords are stored as entry text such as "hold Ctrl+R".
namespace input {
auto keymap_to_json(const keymap& settings) -> std::string;
// Entries that do not parse are skipped and reported; malformed JSON throws serial::error.
auto keymap_from_json(std::string_view text, std::vector<std::string>& problems) -> keymap;

// A missing file yields the defaults.
auto keymap_load(const std::filesystem::path& file, std::vector<std::string>& problems) -> keymap;
auto keymap_save(const std::filesystem::path& file, const keymap& settings) -> void;
}
