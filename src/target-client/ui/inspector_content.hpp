#pragma once

#include "gameplay/client_state.hpp"
#include "ui/inspector_rows.hpp"
#include <filesystem>

struct inspected_item {
    item_id item{};
    auto    operator==(const inspected_item&) const -> bool = default;
};
using inspected_object = std::variant<hovered_vessel_part, hovered_character_walker, hovered_faction_monolith, inspected_item>;

// The rows each kind of object shows in its hover tooltip, by inspector path; the player pins and
// unpins them in the inspector window. Saved with the player's settings as inspector_settings.json.
struct inspector_settings {
    std::vector<std::string> part_pins{"Summary/Kind", "Summary/Damage", "Summary/Turning", "Summary/Thrust", "Summary/Wound", "Summary/About", "Summary/Vessel", "Summary/Owner", "Summary/Stances", "Summary/Contents"};
    std::vector<std::string> character_pins{"Summary/Player", "Summary/Mass", "Summary/Seat", "Summary/Owner", "Summary/Stances"};
    std::vector<std::string> monolith_pins{"Summary/About", "Summary/Owner", "Summary/Stances"};
    std::vector<std::string> item_pins{"Summary/Kind", "Summary/Stack", "Summary/Quality", "Summary/Held", "Summary/Extracts", "Summary/Contents"};
};
// A missing file yields the defaults; malformed JSON throws serial::error.
auto inspector_settings_load(const std::filesystem::path& file) -> inspector_settings;
auto inspector_settings_save(const std::filesystem::path& file, const inspector_settings& settings) -> void;
auto pins_of(inspector_settings& settings, const inspected_object& object) -> std::vector<std::string>&;

// Shared by the inspector window and every tooltip that shows an object, which pass on the inspect
// action through it.
struct inspector_shared_state {
    inspector_settings              settings;
    std::set<std::string>           toggled;      // Rows whose collapsed state differs from the default, by path.
    std::string                     inspect_keys; // Shown in tooltips.
    std::optional<inspected_object> requested;    // Taken by the host to open the inspector.
    bool                            wz_settings_changed{};
};

// Fills the rows of the object, Summary, State and Properties, and returns its title; none once the
// object is gone.
auto inspect_object(inspector_rows& out, const client_state& client, uint64_t terrain_seed, const inspected_object& target) -> std::optional<std::string>;
auto inspect_item_stack(inspector_rows& out, const std::shared_ptr<const item_stack>& p_stack) -> std::string;
