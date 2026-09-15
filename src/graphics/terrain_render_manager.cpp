#include "graphics/terrain_render_manager.hpp"

#include "graphics/cpu/mesh.hpp"
#include "graphics/graphics_asset_manager.hpp"
#include "graphics/render_scene.hpp"
#include "graphics/renderer.hpp"
#include "graphics/terrain_mesh.hpp"

namespace {

using terrain_system::chunk_id;

constexpr size_t k_max_mesh_in_flight       = 64;
constexpr size_t k_max_submissions_per_call = 16;

[[nodiscard]] auto lod_debug_color(int lod) noexcept -> glm::vec4 {
    // Two complete HSV hue rotations over inclusive LOD0..LOD15. Keeping value below 1 leaves
    // enough headroom for the PBR lighting to show the terrain's shape through the debug color.
    const float hue = std::fmod(2.0f * static_cast<float>(std::clamp(lod, 0, 15)) / 15.0f, 1.0f);
    const float h6  = hue * 6.0f;
    const float c   = 0.85f;
    const float x   = c * (1.0f - std::abs(std::fmod(h6, 2.0f) - 1.0f));
    glm::vec3   rgb;
    switch (static_cast<int>(std::floor(h6)) % 6) {
    case 0:
        rgb = {c, x, 0.0f};
        break;
    case 1:
        rgb = {x, c, 0.0f};
        break;
    case 2:
        rgb = {0.0f, c, x};
        break;
    case 3:
        rgb = {0.0f, x, c};
        break;
    case 4:
        rgb = {x, 0.0f, c};
        break;
    default:
        rgb = {c, 0.0f, x};
        break;
    }
    return {rgb + glm::vec3{0.05f}, 1.0f};
}

[[nodiscard]] auto to_primary_vertices(const cpu_mesh& mesh) -> std::vector<primary_meshing_simple_vertex> {
    const auto                                 positions = mesh.vertices().positions();
    const auto                                 normals   = mesh.vertices().normals();
    const auto                                 texcoords = mesh.vertices().texcoords0();
    const auto                                 tangents  = mesh.vertices().tangents();
    std::vector<primary_meshing_simple_vertex> result(mesh.vertices().vertex_count());
    for (size_t i = 0; i < result.size(); ++i) {
        result[i] = {.position = positions[i],
                     .normal   = normals[i],
                     .tangent  = tangents[i],
                     .texcoord = texcoords[i]};
    }
    return result;
}

[[nodiscard]] auto active_chunk_at(
    glm::dvec3                                                    position,
    const std::unordered_map<chunk_id, double, chunk_id::hasher>& active) -> std::optional<chunk_id> {
    for (int lod = 0; lod <= 15; ++lod) {
        const chunk_id candidate = terrain_system::locate(position, lod).id;
        if (active.contains(candidate))
            return candidate;
    }
    return std::nullopt;
}

[[nodiscard]] auto chunks_touch(chunk_id a, chunk_id b) noexcept -> bool {
    const glm::dvec3 a_min = terrain_system::chunk_origin_in_meters(a);
    const glm::dvec3 a_max = a_min + glm::dvec3(terrain_system::chunk_span_in_meters(a.lod));
    const glm::dvec3 b_min = terrain_system::chunk_origin_in_meters(b);
    const glm::dvec3 b_max = b_min + glm::dvec3(terrain_system::chunk_span_in_meters(b.lod));
    return a_min.x <= b_max.x && b_min.x <= a_max.x &&
           a_min.y <= b_max.y && b_min.y <= a_max.y &&
           a_min.z <= b_max.z && b_min.z <= a_max.z;
}

[[nodiscard]] constexpr auto signature_mix(uint64_t value) noexcept -> uint64_t {
    value ^= value >> 30;
    value *= 0xbf58476d1ce4e5b9ULL;
    value ^= value >> 27;
    value *= 0x94d049bb133111ebULL;
    return value ^ (value >> 31);
}

struct transition_description {
    std::vector<terrain_render::terrain_transition_source> coarse_sources;
    uint64_t                                               signature{0xcbf29ce484222325ULL};
};

[[nodiscard]] auto describe_transitions(
    chunk_id                                                      id,
    const std::unordered_map<chunk_id, double, chunk_id::hasher>& active,
    const terrain_system::world&                                  world) -> transition_description {
    transition_description result;
    const glm::dvec3       min_corner = terrain_system::chunk_origin_in_meters(id);
    const double           span       = terrain_system::chunk_span_in_meters(id.lod);
    const double           epsilon    = std::max(0.001, terrain_system::cell_size_in_meters(id.lod) * 0.01);

    const auto add_signature = [&](uint64_t value) {
        result.signature = signature_mix(result.signature ^ signature_mix(value));
    };

    // Probe all 26 exterior directions. Face-only ownership leaves an ambiguous scalar where two
    // or three differently coarse neighbors meet; edge/corner sources let every incident mesh
    // select the same coarsest field at that junction.
    for (int dz = -1; dz <= 1; ++dz) {
        for (int dy = -1; dy <= 1; ++dy) {
            for (int dx = -1; dx <= 1; ++dx) {
                if (dx == 0 && dy == 0 && dz == 0)
                    continue;
                const std::array<int8_t, 3> direction{
                    static_cast<int8_t>(dx),
                    static_cast<int8_t>(dy),
                    static_cast<int8_t>(dz)};
                glm::dvec3 probe = min_corner + glm::dvec3(span * 0.5);
                for (int axis = 0; axis < 3; ++axis) {
                    if (direction[static_cast<size_t>(axis)] < 0)
                        probe[axis] = min_corner[axis] - epsilon;
                    else if (direction[static_cast<size_t>(axis)] > 0)
                        probe[axis] = min_corner[axis] + span + epsilon;
                }
                const std::optional<chunk_id> neighbor = active_chunk_at(probe, active);
                if (!neighbor || neighbor->lod <= id.lod)
                    continue;

                const uint64_t direction_code = static_cast<uint64_t>((dz + 1) * 9 + (dy + 1) * 3 + dx + 1);
                add_signature(direction_code);
                add_signature(static_cast<uint64_t>(chunk_id::hasher{}(*neighbor)));
                const std::optional<terrain_system::chunk> snapshot = world.try_get_chunk(*neighbor);
                add_signature(snapshot ? snapshot->m_version : 0);
                if (snapshot) {
                    result.coarse_sources.push_back({.id                = *neighbor,
                                                     .snapshot          = *snapshot,
                                                     .contact_direction = direction});
                }
            }
        }
    }
    return result;
}

} // namespace

auto terrain_render_manager::material_for(renderer& engine, int lod) -> handle_primary_pbr_material {
    if (!m_color_by_lod) {
        if (!m_default_material) {
            graphics_asset_manager assets(engine);
            m_default_material = assets.upload_solid_material({0.55f, 0.55f, 0.58f, 1.0f}, 0.0f, 0.9f);
        }
        return *m_default_material;
    }

    const size_t index = static_cast<size_t>(std::clamp(lod, 0, 15));
    if (!m_lod_materials[index]) {
        graphics_asset_manager assets(engine);
        m_lod_materials[index] = assets.upload_solid_material(lod_debug_color(lod), 0.0f, 0.82f);
    }
    return *m_lod_materials[index];
}

auto terrain_render_manager::update(renderer&                              engine,
                                    render_scene&                          scene,
                                    thread_pool&                           workers,
                                    const terrain_system::world&           world,
                                    const terrain_system::world_partition& interest) -> void {
    // Material changes do not invalidate or rebuild meshes. Staged meshes have no scene object and
    // pick up the current material only when their cover transaction commits.
    if (std::exchange(m_materials_dirty, false)) {
        for (auto& [id, tracked] : m_tracked) {
            if (!tracked.has_render_object)
                continue;
            if (rendered_object_primary* object = scene.get(tracked.render_handle)) {
                object->simple_pbr.material = {
                    .handle = material_for(engine, id.lod),
                    .state  = render_asset_state::ready,
                };
            }
        }
    }

    std::vector<pending_result> completed;
    {
        std::scoped_lock lock(m_pending_mutex);
        for (auto it = m_pending.begin(); it != m_pending.end();) {
            const bool done = it->is_empty || [&] {
                const primary_mesh_upload_result upload = engine.poll_primary_mesh_upload(it->ticket);
                return upload.state == render_asset_state::ready || upload.state == render_asset_state::failed;
            }();
            if (done) {
                completed.push_back(*it);
                it = m_pending.erase(it);
            } else {
                ++it;
            }
        }
    }

    const uint64_t render_revision = interest.render_revision();
    const uint64_t edit_revision   = world.edit_revision();
    if (completed.empty() && m_submission_scan_complete && render_revision == m_last_render_revision &&
        edit_revision == m_last_edit_revision)
        return;

    const auto& final_cover = interest.render_chunks();

    // Converge toward the partition's ready cover one octree level at a time. If generation gets
    // far ahead of meshing, jumping directly from an active LOD15 parent to thousands of final
    // descendants would make the atomic handoff wait for the whole root. Immediate children keep
    // each replacement transaction bounded to eight meshes while preserving a complete cover.
    std::unordered_map<chunk_id, double, chunk_id::hasher> final_ancestors = final_cover;
    for (const auto& [id, distance] : final_cover) {
        chunk_id ancestor = id;
        while (ancestor.lod < 15) {
            ancestor                  = ancestor.get_parent();
            const auto [it, inserted] = final_ancestors.try_emplace(ancestor, distance);
            if (!inserted)
                it->second = std::min(it->second, distance);
        }
    }

    std::unordered_map<chunk_id, double, chunk_id::hasher> should_render;
    should_render.reserve(final_cover.size());
    for (const auto& [id, tracked] : m_tracked) {
        if (!tracked.active)
            continue;
        if (const auto final = final_cover.find(id); final != final_cover.end()) {
            should_render.emplace(id, final->second);
            continue;
        }
        if (id.lod > 0 && final_ancestors.contains(id)) {
            for (chunk_id child : id.get_childs()) {
                if (const auto descendant = final_ancestors.find(child); descendant != final_ancestors.end())
                    should_render.emplace(child, descendant->second);
            }
            continue;
        }

        chunk_id ancestor = id;
        while (ancestor.lod < 15) {
            ancestor = ancestor.get_parent();
            if (const auto final = final_cover.find(ancestor); final != final_cover.end()) {
                should_render.emplace(ancestor, final->second);
                break;
            }
        }
    }

    // An in-flight or uploaded initial fallback is also an anchor. Without this, a faster density
    // selector can advance from a root to its descendants before the root mesh finishes, causing
    // each completed fallback to be rejected while the renderer chases a moving cover.
    std::unordered_set<chunk_id, chunk_id::hasher> pending_anchors = m_in_flight;
    for (const auto& [id, tracked] : m_tracked)
        if (!tracked.active && tracked.staged_ready)
            pending_anchors.insert(id);

    // A pending fallback must never displace an already active overlapping cover. This occurs
    // when movement reverses while a coarsening mesh is still uploading: the old logic anchored
    // that coarse result on top of its active descendants and could commit both covers.
    std::unordered_set<chunk_id, chunk_id::hasher> active_ancestors;
    for (const auto& [id, tracked] : m_tracked) {
        if (!tracked.active)
            continue;
        chunk_id ancestor = id;
        active_ancestors.insert(ancestor);
        while (ancestor.lod < 15) {
            ancestor = ancestor.get_parent();
            active_ancestors.insert(ancestor);
        }
    }
    for (chunk_id id : pending_anchors) {
        bool     overlaps_active = active_ancestors.contains(id);
        chunk_id ancestor        = id;
        for (;;) {
            if (const auto tracked = m_tracked.find(ancestor);
                tracked != m_tracked.end() && tracked->second.active) {
                overlaps_active = true;
                break;
            }
            if (ancestor.lod == 15)
                break;
            ancestor = ancestor.get_parent();
        }
        if (overlaps_active)
            continue;
        if (const auto descendants = final_ancestors.find(id); descendants != final_ancestors.end()) {
            should_render.emplace(id, descendants->second);
            continue;
        }
        ancestor = id;
        while (ancestor.lod < 15) {
            ancestor = ancestor.get_parent();
            if (const auto final = final_cover.find(ancestor); final != final_cover.end()) {
                should_render.emplace(ancestor, final->second);
                break;
            }
        }
    }

    std::unordered_set<chunk_id, chunk_id::hasher> selected_ancestors;
    for (const auto& [id, distance] : should_render) {
        chunk_id ancestor = id;
        selected_ancestors.insert(ancestor);
        while (ancestor.lod < 15) {
            ancestor = ancestor.get_parent();
            selected_ancestors.insert(ancestor);
        }
    }
    for (const auto& [id, distance] : final_cover) {
        bool     has_selected_ancestor = false;
        chunk_id ancestor              = id;
        for (;;) {
            if (should_render.contains(ancestor)) {
                has_selected_ancestor = true;
                break;
            }
            if (ancestor.lod == 15)
                break;
            ancestor = ancestor.get_parent();
        }
        const bool has_selected_descendant = selected_ancestors.contains(id);
        if (!has_selected_ancestor && !has_selected_descendant)
            should_render.emplace(id, distance);
    }

    std::unordered_map<chunk_id, transition_description, chunk_id::hasher> transition_cache;
    transition_cache.reserve(should_render.size());
    const auto transitions_for = [&](chunk_id id) -> transition_description& {
        if (const auto found = transition_cache.find(id); found != transition_cache.end())
            return found->second;
        return transition_cache.emplace(id, describe_transitions(id, should_render, world)).first->second;
    };

    for (const pending_result& result : completed) {
        m_in_flight.erase(result.id);
        const std::optional<terrain_system::chunk> current     = world.try_get_chunk(result.id);
        const bool                                 is_desired  = should_render.contains(result.id);
        const bool                                 still_valid = is_desired && current && current->m_version == result.snapshot_version &&
                                                                 transitions_for(result.id).signature == result.transition_signature;
        if (!still_valid) {
            if (!result.is_empty) {
                const primary_mesh_upload_result upload = engine.take_primary_mesh_upload_result(result.ticket);
                if (upload.mesh)
                    engine.destroy_primary_mesh(upload.mesh);
            }
            continue;
        }

        tracked_chunk& tracked = m_tracked[result.id];
        if (result.is_empty) {
            if (tracked.has_staged_mesh)
                engine.destroy_primary_mesh(tracked.staged_mesh_handle);
            tracked.staged_version              = result.snapshot_version;
            tracked.staged_transition_signature = result.transition_signature;
            tracked.staged_ready                = true;
            tracked.staged_empty                = true;
            tracked.has_staged_mesh             = false;
            continue;
        }

        const primary_mesh_upload_result upload = engine.take_primary_mesh_upload_result(result.ticket);
        if (upload.state != render_asset_state::ready || !upload.mesh)
            continue;
        if (tracked.has_staged_mesh)
            engine.destroy_primary_mesh(tracked.staged_mesh_handle);
        tracked.staged_mesh_handle          = upload.mesh;
        tracked.staged_version              = result.snapshot_version;
        tracked.staged_transition_signature = result.transition_signature;
        tracked.staged_ready                = true;
        tracked.staged_empty                = false;
        tracked.has_staged_mesh             = true;
    }

    const auto destroy_active = [&](tracked_chunk& tracked) {
        if (tracked.has_render_object) {
            // Scene destruction is intentionally deferred for frames-in-flight safety. Hide the
            // CPU record now so a replacement cover cannot be drawn together with the retired one.
            if (rendered_object_primary* object = scene.get(tracked.render_handle))
                object->wz_visible = false;
            scene.destroy(tracked.render_handle);
            tracked.has_render_object = false;
        }
        if (tracked.has_active_mesh) {
            engine.destroy_primary_mesh(tracked.active_mesh_handle);
            tracked.has_active_mesh = false;
        }
        tracked.active                      = false;
        tracked.active_version              = 0;
        tracked.active_transition_signature = 0;
    };
    const auto destroy_staged = [&](tracked_chunk& tracked) {
        if (tracked.has_staged_mesh)
            engine.destroy_primary_mesh(tracked.staged_mesh_handle);
        tracked.has_staged_mesh             = false;
        tracked.staged_ready                = false;
        tracked.staged_empty                = false;
        tracked.staged_version              = 0;
        tracked.staged_transition_signature = 0;
    };
    const auto commit_staged = [&](chunk_id id, tracked_chunk& tracked) {
        if (!tracked.staged_ready)
            return;

        if (tracked.staged_empty) {
            destroy_active(tracked);
        } else {
            if (tracked.has_render_object) {
                if (rendered_object_primary* object = scene.get(tracked.render_handle)) {
                    object->simple_mesh.mesh       = tracked.staged_mesh_handle;
                    object->simple_mesh.mesh_state = render_asset_state::ready;
                } else {
                    tracked.has_render_object = false;
                }
            }
            if (!tracked.has_render_object) {
                const handle_primary_pbr_material material = material_for(engine, id.lod);
                const rendered_object_primary     object{
                    .world_anchor    = terrain_system::chunk_origin_in_meters(id),
                    .local_to_anchor = glm::mat4{1.0f},
                    .meshing         = primary_meshing_kind::simple,
                    .shading         = primary_shading_kind::simple_pbr,
                    .simple_mesh     = {.mesh       = tracked.staged_mesh_handle,
                                                 .mesh_state = render_asset_state::ready},
                    .simple_pbr      = {.material = {.handle = material,
                                                     .state  = render_asset_state::ready}},
                };
                tracked.render_handle     = scene.create_primary(object);
                tracked.has_render_object = true;
            }
            if (tracked.has_active_mesh)
                engine.destroy_primary_mesh(tracked.active_mesh_handle);
            tracked.active_mesh_handle = tracked.staged_mesh_handle;
            tracked.has_active_mesh    = true;
        }

        tracked.active                      = true;
        tracked.active_version              = tracked.staged_version;
        tracked.active_transition_signature = tracked.staged_transition_signature;
        tracked.has_staged_mesh             = false;
        tracked.staged_ready                = false;
        tracked.staged_empty                = false;
        tracked.staged_version              = 0;
        tracked.staged_transition_signature = 0;
    };

    for (auto it = m_tracked.begin(); it != m_tracked.end();) {
        if (it->second.active || should_render.contains(it->first)) {
            ++it;
            continue;
        }
        destroy_staged(it->second);
        it = m_tracked.erase(it);
    }

    const bool needs_transaction_planning = std::ranges::any_of(m_tracked, [&](const auto& entry) {
        const tracked_chunk& tracked = entry.second;
        return tracked.staged_ready || (tracked.active && !should_render.contains(entry.first));
    });
    if (needs_transaction_planning) {
        struct replacement_group {
            chunk_id              region;
            std::vector<chunk_id> targets;
            std::vector<chunk_id> removals;
        };
        std::unordered_map<chunk_id, replacement_group, chunk_id::hasher> groups;
        groups.reserve(should_render.size());

        const auto active_ancestor_of = [&](chunk_id id) -> std::optional<chunk_id> {
            chunk_id ancestor = id;
            for (;;) {
                if (const auto tracked = m_tracked.find(ancestor);
                    tracked != m_tracked.end() && tracked->second.active)
                    return ancestor;
                if (ancestor.lod == 15)
                    return std::nullopt;
                ancestor = ancestor.get_parent();
            }
        };
        for (const auto& [id, distance] : should_render) {
            const chunk_id region  = active_ancestor_of(id).value_or(id);
            auto [group, inserted] = groups.try_emplace(region, replacement_group{.region = region});
            group->second.targets.push_back(id);
        }

        std::vector<chunk_id> retire_immediately;
        for (const auto& [id, tracked] : m_tracked) {
            if (!tracked.active || should_render.contains(id))
                continue;
            if (auto group = groups.find(id); group != groups.end()) {
                group->second.removals.push_back(id);
                continue;
            }

            std::optional<chunk_id> desired_ancestor;
            chunk_id                ancestor = id;
            while (ancestor.lod < 15) {
                ancestor = ancestor.get_parent();
                if (should_render.contains(ancestor)) {
                    desired_ancestor = ancestor;
                    break;
                }
            }
            if (desired_ancestor) {
                auto [group, inserted] = groups.try_emplace(
                    *desired_ancestor,
                    replacement_group{.region = *desired_ancestor});
                group->second.removals.push_back(id);
            } else {
                retire_immediately.push_back(id);
            }
        }
        for (chunk_id id : retire_immediately) {
            if (auto tracked = m_tracked.find(id); tracked != m_tracked.end()) {
                destroy_active(tracked->second);
                destroy_staged(tracked->second);
                m_tracked.erase(tracked);
            }
        }

        struct desired_revision {
            chunk_id id;
            uint64_t version;
            uint64_t transition_signature;
        };
        struct transaction_state {
            replacement_group             group;
            std::vector<desired_revision> revisions;
            bool                          needs_change{};
            bool                          changes_existing{};
            bool                          ready{true};
            bool                          commit{};
        };
        std::vector<chunk_id> replacement_regions;
        replacement_regions.reserve(groups.size());
        for (const auto& [region, group] : groups)
            if (!group.removals.empty())
                replacement_regions.push_back(region);

        std::vector<transaction_state> transactions;
        transactions.reserve(groups.size());
        for (auto& [region, group] : groups) {
            bool has_staged_target = false;
            for (chunk_id id : group.targets) {
                if (const auto tracked = m_tracked.find(id);
                    tracked != m_tracked.end() && tracked->second.staged_ready) {
                    has_staged_target = true;
                    break;
                }
            }
            bool touches_replacement = false;
            if (group.removals.empty()) {
                for (chunk_id replacement_region : replacement_regions) {
                    if (chunks_touch(region, replacement_region)) {
                        touches_replacement = true;
                        break;
                    }
                }
            }
            // Stable active chunks need no transaction work. The submission pass below detects a
            // changed world/transition revision; once its replacement is staged it enters this path.
            if (group.removals.empty() && !has_staged_target && !touches_replacement)
                continue;

            transaction_state transaction{.group = std::move(group)};
            transaction.needs_change     = !transaction.group.removals.empty();
            transaction.changes_existing = !transaction.group.removals.empty();
            transaction.revisions.reserve(transaction.group.targets.size());
            for (chunk_id id : transaction.group.targets) {
                const std::optional<terrain_system::chunk> current = world.try_get_chunk(id);
                if (!current) {
                    transaction.needs_change = true;
                    transaction.ready        = false;
                    continue;
                }
                const uint64_t signature      = transitions_for(id).signature;
                const auto     tracked        = m_tracked.find(id);
                const bool     active_ready   = tracked != m_tracked.end() && tracked->second.active &&
                                                tracked->second.active_version == current->m_version &&
                                                tracked->second.active_transition_signature == signature;
                const bool     staged_ready   = tracked != m_tracked.end() && tracked->second.staged_ready &&
                                                tracked->second.staged_version == current->m_version &&
                                                tracked->second.staged_transition_signature == signature;
                transaction.needs_change     |= !active_ready;
                transaction.changes_existing |= tracked != m_tracked.end() && tracked->second.active;
                transaction.ready            &= active_ready || staged_ready;
                transaction.revisions.push_back({id, current->m_version, signature});
            }
            transaction.commit = transaction.needs_change && transaction.ready;
            if (transaction.needs_change)
                transactions.push_back(std::move(transaction));
        }

        // If a ready replacement touches an existing-boundary transaction that is not ready, keep
        // both old contours for now. Once both are ready they commit in this same update, preserving
        // the shared-face scalar invariant throughout streaming.
        bool propagated_block = false;
        do {
            propagated_block = false;
            for (transaction_state& transaction : transactions) {
                if (!transaction.commit)
                    continue;
                for (const transaction_state& neighbor : transactions) {
                    if (!neighbor.commit && neighbor.changes_existing &&
                        chunks_touch(transaction.group.region, neighbor.group.region)) {
                        transaction.commit = false;
                        propagated_block   = true;
                        break;
                    }
                }
            }
        } while (propagated_block);

        for (transaction_state& transaction : transactions) {
            if (!transaction.commit)
                continue;
            for (chunk_id id : transaction.group.removals) {
                if (auto tracked = m_tracked.find(id); tracked != m_tracked.end()) {
                    destroy_active(tracked->second);
                    destroy_staged(tracked->second);
                    m_tracked.erase(tracked);
                }
            }
            for (const desired_revision& revision : transaction.revisions) {
                tracked_chunk& tracked = m_tracked.at(revision.id);
                if (tracked.staged_ready &&
                    tracked.staged_version == revision.version &&
                    tracked.staged_transition_signature == revision.transition_signature)
                    commit_staged(revision.id, tracked);
                else if (tracked.staged_ready)
                    destroy_staged(tracked);
            }
        }
    }

    std::vector<std::pair<chunk_id, double>> ordered(should_render.begin(), should_render.end());
    std::sort(ordered.begin(), ordered.end(), [](const auto& a, const auto& b) { return a.second < b.second; });

    size_t submitted     = 0;
    bool   scan_complete = true;
    for (const auto& [id, distance] : ordered) {
        if (submitted >= k_max_submissions_per_call || m_in_flight.size() >= k_max_mesh_in_flight) {
            scan_complete = false;
            break;
        }
        if (m_in_flight.contains(id))
            continue;

        const std::optional<terrain_system::chunk> source = world.try_get_chunk(id);
        if (!source)
            continue;
        transition_description& transitions = transitions_for(id);
        auto                    tracked     = m_tracked.find(id);
        if (tracked != m_tracked.end()) {
            const bool active_ready = tracked->second.active &&
                                      tracked->second.active_version == source->m_version &&
                                      tracked->second.active_transition_signature == transitions.signature;
            const bool staged_ready = tracked->second.staged_ready &&
                                      tracked->second.staged_version == source->m_version &&
                                      tracked->second.staged_transition_signature == transitions.signature;
            if (active_ready || staged_ready) {
                if (active_ready && tracked->second.staged_ready && !staged_ready)
                    destroy_staged(tracked->second);
                continue;
            }
            if (tracked->second.staged_ready)
                destroy_staged(tracked->second);
        }

        m_in_flight.insert(id);
        ++submitted;
        const uint64_t                     snapshot_version     = source->m_version;
        const uint64_t                     transition_signature = transitions.signature;
        terrain_render::terrain_mesh_input input{.self_id                 = id,
                                                 .self                    = *source,
                                                 .coarse_boundary_sources = std::move(transitions.coarse_sources)};
        workers.submit([this, &engine, id, snapshot_version, transition_signature, input = std::move(input)]() mutable {
            cpu_mesh       mesh = terrain_render::build_terrain_mesh(input, id.lod);
            pending_result result{.id                   = id,
                                  .snapshot_version     = snapshot_version,
                                  .transition_signature = transition_signature,
                                  .is_empty             = mesh.vertices().wz_empty()};
            if (!result.is_empty) {
                auto                  vertices     = to_primary_vertices(mesh);
                const auto            mesh_indices = mesh.indices().indices();
                std::vector<uint32_t> indices(mesh_indices.begin(), mesh_indices.end());
                result.ticket = engine.queue_primary_mesh_upload(std::move(vertices), std::move(indices));
            }
            std::scoped_lock lock(m_pending_mutex);
            m_pending.push_back(std::move(result));
        },
                       15); // completed visible geometry outranks further refinement generation
    }
    m_submission_scan_complete = scan_complete;
    m_last_render_revision     = render_revision;
    m_last_edit_revision       = edit_revision;
}
