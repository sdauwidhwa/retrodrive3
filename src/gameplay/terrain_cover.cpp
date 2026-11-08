#include "gameplay/terrain_cover.hpp"

#include <algorithm>
#include <utility>
#include <vector>

namespace terrain_system {

auto merge_ancestor_path(chunk_distance_map& cover, chunk_id id, double distance) -> void {
    for (;;) {
        const auto [it, inserted] = cover.try_emplace(id, distance);
        if (!inserted)
            it->second = std::min(it->second, distance);
        if (id.lod == 15)
            return;
        id = id.get_parent();
    }
}

auto make_ancestor_closure(const chunk_distance_map& cover) -> chunk_distance_map {
    chunk_distance_map result = cover;
    for (const auto& [id, distance] : cover)
        merge_ancestor_path(result, id, distance);
    return result;
}

auto make_ancestor_set(const chunk_distance_map& cover) -> chunk_id_set {
    chunk_id_set result;
    result.reserve(cover.size());
    for (const auto& [source, distance] : cover) {
        chunk_id id = source;
        for (;;) {
            result.insert(id);
            if (id.lod == 15)
                break;
            id = id.get_parent();
        }
    }
    return result;
}

auto contains_ancestor(const chunk_distance_map& cover, chunk_id id) -> bool {
    for (;;) {
        if (cover.contains(id))
            return true;
        if (id.lod == 15)
            return false;
        id = id.get_parent();
    }
}

auto select_ready_cover(std::span<const chunk_id>            roots,
                        const chunk_distance_map&            desired,
                        const chunk_distance_map&            requested,
                        const std::function<bool(chunk_id)>& is_ready) -> chunk_distance_map {
    std::vector<std::pair<chunk_id, double>> selected;
    selected.reserve(desired.size());

    std::function<bool(chunk_id)> select_subtree = [&](chunk_id node) {
        const size_t rollback_size = selected.size();
        if (desired.contains(node)) {
            if (!is_ready(node))
                return false;
            selected.emplace_back(node, requested.at(node));
            return true;
        }

        for (chunk_id child : node.get_childs()) {
            if (!requested.contains(child) || !select_subtree(child)) {
                selected.resize(rollback_size);
                if (!is_ready(node))
                    return false;
                selected.emplace_back(node, requested.at(node));
                return true;
            }
        }
        return true;
    };

    for (chunk_id root : roots)
        select_subtree(root);

    chunk_distance_map result;
    result.reserve(selected.size());
    result.insert(selected.begin(), selected.end());
    return result;
}

} // namespace terrain_system
