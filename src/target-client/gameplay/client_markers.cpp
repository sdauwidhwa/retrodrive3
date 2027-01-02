#include "gameplay/client_state.hpp"

namespace {
// What the deposit is dug for and how fast; the interaction panel tells the rest.
auto deposit_marker_name(const deposit& value) -> std::string {
    const auto& resource    = deposit_resource_of(value.resource);
    const auto& composition = value.content.traits.material.composition;
    if (composition.empty() || resource.components.empty())
        return std::string{deposit_name(value)};
    return fmt::format("{} · {:.0f}% · {:.2f}×", deposit_name(value), component_share(composition, resource.components.front().component.index) * 100, value.ease);
}
}

auto world_markers(const client_state& client) -> std::vector<world_marker> {
    std::vector<world_marker> markers;
    const auto                walker   = std::ranges::find(client.displayed_character_walkers, client.focus.character, &character_walker_state::id);
    const bool                wz_walks = client.focus.mode == player_game_control_mode::walker && walker != client.displayed_character_walkers.end();
    for (const auto& asset : client.marked_assets) {
        const auto add = [&](const auto& shown) {
            if (const auto found = std::ranges::find(shown, asset.id, [](const auto& value) { return value.id; }); found != shown.end())
                markers.push_back({.name = gameplay_asset_name(asset), .position = found->position, .wz_asset = true});
        };
        if (asset.kind == gameplay_asset_kind::vessel)
            add(client.displayed_vessels);
        else if (!wz_walks || asset.id != walker->id || wz_camera_detached(client))
            add(client.displayed_character_walkers);
    }
    // Bare hands mark nothing: they gather loose stones, which would otherwise always be marked.
    if (wz_walks && walker->held_main_hand && walker->inventories)
        for (const auto& shown : client.displayed_deposits)
            if (shown.value.id.kind == deposit_class::finite && held_extractor(*walker->inventories, walker->id, walker->held_main_hand, shown.value.resource))
                markers.push_back({.name = deposit_marker_name(shown.value), .position = shown.value.center + glm::dvec3{shown.value.rotation * glm::vec3{0, deposit_display_radius(shown), 0}}});
    return markers;
}

auto project_marker(const client_state& client, glm::vec2 viewport, glm::dvec3 position) -> projected_marker {
    const auto clip   = client.camera.render_to_clip(viewport.x / viewport.y, client.camera.position) * glm::vec4{glm::vec3{position - client.camera.position}, 1};
    const auto half   = viewport * 0.5f;
    // Behind the camera the signs still tell which way to turn.
    const auto offset = glm::vec2{clip.x, -clip.y} * half / std::max(std::abs(clip.w), 1e-6f);
    const auto edge   = glm::max(half - glm::vec2{k_marker_edge}, glm::vec2{1});
    const auto excess = std::max(std::abs(offset.x) / edge.x, std::abs(offset.y) / edge.y);
    if (clip.w > 0 && excess <= 1)
        return {.point = half + offset, .wz_in_view = true};
    return {
        .point      = excess > 1e-6f ? half + offset / excess : half + glm::vec2{0, edge.y},
        .wz_in_view = false
    };
}
