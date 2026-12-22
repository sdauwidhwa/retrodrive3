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

auto aimed_deposit(const client_state& client) -> const displayed_deposit* {
    const auto walker = std::ranges::find(client.displayed_character_walkers, client.focus.character, &character_walker_state::id);
    const auto ahead  = client.camera.target - client.camera.position;
    if (client.focus.mode != player_game_control_mode::walker || walker == client.displayed_character_walkers.end() || glm::length(ahead) <= 0)
        return nullptr;
    const auto* p_held = walker->inventories ? held_module<hand_extractor_module>(*walker->inventories) : nullptr;
    double      reach  = p_held ? p_held->reach : 0;
    if (!p_held)
        for (const auto& definition : game_content().items)
            if (const auto* p_extractor = find_module<hand_extractor_module>(definition))
                reach = std::max(reach, p_extractor->reach);
    const auto               direction = glm::normalize(ahead);
    const displayed_deposit* p_aimed   = nullptr;
    double                   nearest   = std::numeric_limits<double>::infinity();
    for (const auto& shown : client.displayed_deposits) {
        if (shown.value.id.kind != deposit_class::finite || glm::distance(walker->position, shown.value.center) - shown.value.radius > reach)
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
            p_aimed = &shown;
        }
    }
    return p_aimed;
}

auto describe_nearby_deposits(const client_state& client) -> std::string {
    std::vector<const displayed_deposit*> sorted;
    for (const auto& shown : client.displayed_deposits)
        sorted.push_back(&shown);
    const auto here = client.camera.position;
    std::ranges::sort(sorted, {}, [&](const displayed_deposit* p_shown) { return glm::distance(p_shown->value.center, here) - p_shown->value.radius; });
    std::string text = fmt::format("Deposits: {} shown, {} cells to scan", client.displayed_deposits.size(), client.deposit_scan.size());
    for (size_t i = 0; i < std::min<size_t>(sorted.size(), 4); ++i) {
        const auto& shown  = *sorted[i];
        text              += fmt::format("\n  {} at {:.0f} m", deposit_name(shown.value), glm::distance(shown.value.center, here) - shown.value.radius);
        if (shown.value.id.kind == deposit_class::finite)
            text += fmt::format(", {} {} of {} left", shown.remaining, item_definition_of(shown.value.content.kind).name, shown.value.content.count);
    }
    return text;
}
