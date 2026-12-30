#include "gameplay/client_state.hpp"
#include "gameplay/game_content.hpp"
#include "gameplay/game_state.hpp"
#include "perf/zone_marker.hpp"
#include <chrono>
#include <fmt/format.h>

namespace {
constexpr double k_shown_finite = 300.0, k_shown_core = 6000.0, k_rescan_distance = 20.0;
constexpr auto   k_scan_budget = std::chrono::microseconds{1500};

auto shown_distance(deposit_class kind) -> double { return kind == deposit_class::core ? k_shown_core : k_shown_finite; }
}

auto update_client_deposits(client_state& client, const game_state& state) -> void {
    perf_zone_cpu zone("client:deposits");
    const auto    here = client.camera.position;
    if (!client.deposit_scan_center || glm::distance(*client.deposit_scan_center, here) > k_rescan_distance) {
        client.deposit_scan_center = here;
        client.deposit_scan.clear();
        for (const auto kind : {deposit_class::core, deposit_class::finite})
            for (const auto id : deposit_cells_near(here, shown_distance(kind), kind))
                if (!client.deposit_cache.contains(id))
                    client.deposit_scan.push_back(id);
        // Taken from the back, nearest first within each class, cores before finite deposits.
        std::ranges::reverse(client.deposit_scan);
        std::erase_if(client.deposit_cache, [&](const auto& item) {
            const auto cell = deposit_cell_size(item.first.kind);
            return glm::distance((glm::dvec3{static_cast<double>(item.first.x), static_cast<double>(item.first.y), static_cast<double>(item.first.z)} + 0.5) * cell, here) > 2 * shown_distance(item.first.kind) + cell;
        });
    }
    const auto start = std::chrono::steady_clock::now();
    while (!client.deposit_scan.empty() && std::chrono::steady_clock::now() - start < k_scan_budget) {
        const auto id = client.deposit_scan.back();
        client.deposit_scan.pop_back();
        client.deposit_cache.emplace(id, deposit_at(state.terrain_world().seed(), id));
    }
    client.displayed_deposits.clear();
    for (const auto& [id, found] : client.deposit_cache) {
        if (!found || glm::distance(found->center, here) > shown_distance(id.kind) + found->radius)
            continue;
        const auto taken = id.kind == deposit_class::finite ? state.deposit_taken(id) : 0;
        if (id.kind == deposit_class::finite && taken >= found->content.count)
            continue;
        client.displayed_deposits.push_back({*found, found->content.count - std::min(taken, found->content.count)});
    }
}

auto aimed_extract_target(const client_state& client, const game_state& state) -> std::optional<aimed_extract> {
    const auto walker = std::ranges::find(client.displayed_character_walkers, client.focus.character, &character_walker_state::id);
    const auto ahead  = client.camera.target - client.camera.position;
    if (client.focus.mode != player_game_control_mode::walker || walker == client.displayed_character_walkers.end() || glm::length(ahead) <= 0)
        return std::nullopt;
    // Without a tool for a deposit, the longest reach of any, so the readout can name the tools.
    double reach_any = character_walker_capabilities_of().bare_hands.reach;
    for (const auto& definition : game_content().items)
        if (const auto* p_extractor = find_module<hand_extractor_module>(definition))
            reach_any = std::max(reach_any, p_extractor->reach);
    const auto                   direction = glm::normalize(ahead);
    std::optional<aimed_extract> aimed;
    double                       nearest = std::numeric_limits<double>::infinity();
    for (const auto& shown : client.displayed_deposits) {
        if (shown.value.id.kind != deposit_class::finite)
            continue;
        const auto* p_held = walker->inventories ? held_extractor(*walker->inventories, walker->id, walker->held_main_hand, shown.value.resource) : nullptr;
        if (glm::distance(walker->position, shown.value.center) - shown.value.radius > (p_held ? p_held->reach : reach_any))
            continue;
        const double radius = deposit_display_radius(shown);
        const auto   offset = shown.value.center - client.camera.position;
        const auto   along  = glm::dot(offset, direction);
        const auto   miss2  = glm::dot(offset, offset) - along * along;
        if (miss2 > radius * radius)
            continue;
        const auto entry = along - std::sqrt(radius * radius - miss2);
        if (along + radius > 0 && entry < nearest) {
            nearest = entry;
            aimed   = &shown;
        }
    }
    // Trunks standing in the character's tree cell and the 26 around it.
    const auto reach  = character_walker_capabilities_of().bare_hands.reach;
    const auto center = tree_cell_of(walker->position);
    for (int64_t z = -1; z <= 1; ++z)
        for (int64_t y = -1; y <= 1; ++y)
            for (int64_t x = -1; x <= 1; ++x)
                for (const auto& value : *state.trees_in_cell({center.x + x, center.y + y, center.z + z})) {
                    if (tree_trunk_distance(value, walker->position) > reach)
                        continue;
                    const glm::dvec3 up{value.up};
                    const auto       offset = client.camera.position - value.base;
                    const auto       across = direction - up * glm::dot(direction, up);
                    const auto       from   = offset - up * glm::dot(offset, up);
                    const double     a      = glm::dot(across, across);
                    const double     b      = glm::dot(from, across);
                    const double     radius = value.trunk_radius;
                    const double     disc   = b * b - a * (glm::dot(from, from) - radius * radius);
                    if (a <= 0 || disc < 0)
                        continue;
                    const double entry = (-b - std::sqrt(disc)) / a;
                    const double along = glm::dot(offset + direction * entry, up);
                    if (entry > 0 && along >= 0 && along <= value.height && entry < nearest) {
                        nearest = entry;
                        aimed   = value;
                    }
                }
    return aimed;
}

auto describe_nearby_deposits(const client_state& client) -> std::vector<debug_table_row> {
    std::vector<const displayed_deposit*> sorted;
    for (const auto& shown : client.displayed_deposits)
        sorted.push_back(&shown);
    const auto here = client.camera.position;
    std::ranges::sort(sorted, {}, [&](const displayed_deposit* p_shown) { return glm::distance(p_shown->value.center, here) - p_shown->value.radius; });
    std::vector<debug_table_row> rows{
        {.label = "Deposits", .values = {"at m", "left", "of"}, .note = fmt::format("{} shown, {} cells to scan", client.displayed_deposits.size(), client.deposit_scan.size()), .wz_header = true}
    };
    for (size_t i = 0; i < std::min<size_t>(sorted.size(), 4); ++i) {
        const auto&     shown = *sorted[i];
        debug_table_row row{.label = std::string{deposit_name(shown.value)}, .values = {fmt::format("{:.0f}", glm::distance(shown.value.center, here) - shown.value.radius)}};
        if (shown.value.id.kind == deposit_class::finite) {
            row.values.push_back(fmt::format("{}", shown.remaining));
            row.values.push_back(fmt::format("{}", shown.value.content.count));
            row.note = item_definition_of(shown.value.content.kind).name;
        }
        rows.push_back(std::move(row));
    }
    return rows;
}
