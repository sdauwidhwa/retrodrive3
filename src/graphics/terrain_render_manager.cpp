#include "graphics/terrain_render_manager.hpp"

#include "graphics/cpu/mesh.hpp"
#include "graphics/graphics_asset_manager.hpp"
#include "graphics/render_scene.hpp"
#include "graphics/renderer.hpp"
#include "graphics/terrain_mesh.hpp"
#include "log/log.hpp"

namespace {

using terrain_system::chunk_id;
using should_render_map = std::unordered_map<chunk_id, double, chunk_id::hasher>;

constexpr size_t k_max_mesh_in_flight       = 64;
constexpr size_t k_max_submissions_per_call = 16;

// An invalid ticket means the renderer rejected admission (normally because its CPU upload
// backlog is full). Treat that as a finished, unsuccessful attempt so update() releases the
// chunk's in-flight slot and may retry later. A missing record for a previously valid ticket is
// terminal for the same reason: there is no upload left that could ever become ready.
[[nodiscard]] constexpr auto mesh_upload_attempt_finished(bool                 is_empty,
                                                          async_upload_ticket  ticket,
                                                          render_asset_state   state) noexcept -> bool {
    return is_empty || ticket.value == 0 || state == render_asset_state::missing ||
           state == render_asset_state::ready || state == render_asset_state::failed;
}

static_assert(mesh_upload_attempt_finished(false, {}, render_asset_state::queued));
static_assert(mesh_upload_attempt_finished(false, {.value = 1}, render_asset_state::missing));
static_assert(!mesh_upload_attempt_finished(false, {.value = 1}, render_asset_state::queued));
static_assert(!mesh_upload_attempt_finished(false, {.value = 1}, render_asset_state::uploading));
static_assert(mesh_upload_attempt_finished(false, {.value = 1}, render_asset_state::ready));
static_assert(mesh_upload_attempt_finished(false, {.value = 1}, render_asset_state::failed));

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

[[nodiscard]] constexpr auto hash_mix64(uint64_t value) noexcept -> uint64_t {
    value ^= value >> 30;
    value *= 0xbf58476d1ce4e5b9ULL;
    value ^= value >> 27;
    value *= 0x94d049bb133111ebULL;
    return value ^ (value >> 31);
}

// Finds the chunk that should_render says currently owns world position `position`, at whichever
// LOD that turns out to be. should_render is a non-overlapping cover (each point belongs to at
// most one entry), so the search order across LODs does not affect which entry (if any) is found.
[[nodiscard]] auto find_should_render_owner(glm::dvec3 position, const should_render_map& should_render)
    -> std::optional<chunk_id> {
    for (int lod = 0; lod <= 15; ++lod) {
        const chunk_id candidate = terrain_system::locate(position, lod).id;
        if (should_render.contains(candidate))
            return candidate;
    }
    return std::nullopt;
}

// Everything a background worker needs to build one chunk's mesh, plus a signature identifying
// exactly which inputs it was computed from. boundary_neighbors is only ever non-empty for
// terrain_render::terrain_mesh_algorithm::smooth; the cubic mesher has no cross-chunk inputs at
// all, so its signature is just the algorithm tag plus the chunk's own data version -- switching
// *to* cubic mode makes every chunk's dependency list vanish and its commit gate (see
// dependency checks trivially always pass, exactly like before this feature existed.
struct mesh_build_plan {
    std::vector<terrain_render::smooth_boundary_neighbor> boundary_neighbors;
    uint64_t                                              signature{};
    bool                                                  inputs_available{true};
};

// Probes all 26 exterior face/edge/corner directions around `id` and records every strictly
// coarser should_render neighbor found. Face-only ownership would leave an ambiguous scalar where
// two or three differently coarse neighbors meet, so edge/corner probes are included too: every
// chunk incident to such a junction runs this same probe and so independently reaches the same
// neighbor set, letting sample_smooth_sdf's coarsest-wins rule pick one canonical value there
// without any chunk needing to coordinate with another.
[[nodiscard]] auto plan_mesh_build(chunk_id                               id,
                                   const terrain_system::chunk&           self,
                                   terrain_render::terrain_mesh_algorithm algorithm,
                                   const should_render_map&               should_render,
                                   const terrain_system::world&           world) -> mesh_build_plan {
    mesh_build_plan plan;
    plan.signature = hash_mix64(hash_mix64(static_cast<uint64_t>(algorithm)) ^ hash_mix64(self.m_version));
    if (algorithm != terrain_render::terrain_mesh_algorithm::smooth)
        return plan;

    const glm::dvec3 min_corner = terrain_system::chunk_origin_in_meters(id);
    const double     span       = terrain_system::chunk_span_in_meters(id.lod);
    const double     epsilon    = std::max(0.001, terrain_system::cell_size_in_meters(id.lod) * 0.01);

    // A neighbor coarser than id by more than one level can be wide enough that a diagonal probe
    // right next to a face probe still lands inside that same oversized neighbor -- id's footprint
    // may cover only a fraction of that neighbor's face, so nothing about the diagonal direction
    // actually reaches a second, genuinely different chunk. Recording it anyway would add a
    // redundant edge/corner entry for a plain face: the same neighbor sampled a second time with
    // sample_coarse_edge_or_corner's trilinear fit instead of sample_coarse_face's, which is not
    // guaranteed to agree with the face value at every point on it, and would fight it in
    // sample_smooth_sdf's exact-bucket averaging right where the two happen to disagree. Probing
    // faces first and skipping any edge/corner whose neighbor a face already claimed rules that
    // out: an edge/corner is only ever recorded when it reaches a chunk no lower-axis probe did,
    // which is exactly a genuine multi-way LOD junction.
    std::unordered_set<chunk_id, chunk_id::hasher> claimed;
    const auto                                     probe_direction = [&](std::array<int8_t, 3> direction, int contact_axes) {
        glm::dvec3 probe = min_corner + glm::dvec3(span * 0.5);
        for (int axis = 0; axis < 3; ++axis) {
            if (direction[static_cast<size_t>(axis)] < 0)
                probe[axis] = min_corner[axis] - epsilon;
            else if (direction[static_cast<size_t>(axis)] > 0)
                probe[axis] = min_corner[axis] + span + epsilon;
        }
        const std::optional<chunk_id> neighbor = find_should_render_owner(probe, should_render);
        if (!neighbor || neighbor->lod <= id.lod)
            return;
        if (contact_axes > 1 && claimed.contains(*neighbor))
            return;
        const std::optional<terrain_system::chunk> snapshot = world.try_get_chunk(*neighbor);
        if (!snapshot) {
            // `should_render` says this coarse chunk owns the other side of the seam. Building
            // without it would silently produce an unconstrained edge and let that cracked mesh
            // commit as if it had no dependency at all. Leave the plan incomplete and retry once
            // the immutable neighbor snapshot is available.
            plan.inputs_available = false;
            return;
        }

        claimed.insert(*neighbor);
        plan.boundary_neighbors.push_back({.id = *neighbor, .snapshot = *snapshot, .contact_direction = direction});
        const uint64_t direction_code = static_cast<uint64_t>((direction[2] + 1) * 9 + (direction[1] + 1) * 3 + direction[0] + 1);
        plan.signature                = hash_mix64(plan.signature ^
                                                   hash_mix64(direction_code ^
                                                              hash_mix64(static_cast<uint64_t>(chunk_id::hasher{}(*neighbor))) ^
                                                              hash_mix64(snapshot->m_version)));
    };

    const auto for_each_direction = [](int min_axes, int max_axes, auto&& visit) {
        for (int dz = -1; dz <= 1; ++dz) {
            for (int dy = -1; dy <= 1; ++dy) {
                for (int dx = -1; dx <= 1; ++dx) {
                    const int contact_axes = (dx != 0) + (dy != 0) + (dz != 0);
                    if (contact_axes < min_axes || contact_axes > max_axes)
                        continue;
                    visit(std::array<int8_t, 3>{static_cast<int8_t>(dx), static_cast<int8_t>(dy), static_cast<int8_t>(dz)},
                          contact_axes);
                }
            }
        }
    };
    for_each_direction(1, 1, probe_direction); // faces
    for_each_direction(2, 3, probe_direction); // edges, then corners
    return plan;
}

// Initial visibility requires all borrowed coarse neighbors to exist already. Rebuilds additionally
// allow a coarse revision and its fine dependents to commit atomically (see update), but this small
// predicate captures the base case and is useful to keep dependency discovery independently
// testable. It cannot deadlock: plan_mesh_build only records strictly coarser neighbors, so the
// relation is acyclic and terminates by LOD15.
[[nodiscard]] auto dependencies_satisfied(const mesh_build_plan&                                plan,
                                          const std::unordered_set<chunk_id, chunk_id::hasher>& active_ids) noexcept
    -> bool {
    for (const terrain_render::smooth_boundary_neighbor& neighbor : plan.boundary_neighbors)
        if (!active_ids.contains(neighbor.id))
            return false;
    return true;
}

} // namespace

auto terrain_render::run_streaming_self_check(uint64_t seed) -> void {
    using terrain_system::chunk;
    using terrain_system::chunk_id;
    using terrain_system::world;

    log_info("terrain streaming self-check: starting (seed={})", seed);

    world             sample_world(seed);
    should_render_map should_render;

    const chunk_id coarse_id{.lod = 1, .z = 0, .y = 0, .x = 0};
    const chunk_id fine_id{.lod = 0, .z = 0, .y = 0, .x = 2}; // touches coarse_id's -X face
    const chunk_id unrelated_id{.lod = 0, .z = 100, .y = 100, .x = 100};
    should_render.emplace(coarse_id, 0.0);
    should_render.emplace(fine_id, 0.0);
    should_render.emplace(unrelated_id, 0.0);

    static_cast<void>(sample_world.get_or_create_chunk(coarse_id));
    static_cast<void>(sample_world.get_or_create_chunk(fine_id));
    static_cast<void>(sample_world.get_or_create_chunk(unrelated_id));

    // Cubic mode never borrows from a neighbor, no matter how the octree looks around it.
    const chunk           fine_chunk = *sample_world.try_get_chunk(fine_id);
    const mesh_build_plan cubic_plan = plan_mesh_build(
        fine_id,
        fine_chunk,
        terrain_render::terrain_mesh_algorithm::cubic,
        should_render,
        sample_world);
    log_info("terrain streaming self-check: cubic plan has {} boundary neighbors (expect 0)",
             cubic_plan.boundary_neighbors.size());

    // Smooth mode must find exactly the one coarser touching neighbor (coarse_id), never the
    // same-LOD unrelated chunk, and the gate must require exactly that neighbor to be active.
    const mesh_build_plan smooth_plan = plan_mesh_build(
        fine_id,
        fine_chunk,
        terrain_render::terrain_mesh_algorithm::smooth,
        should_render,
        sample_world);
    const bool found_exactly_coarse_neighbor = smooth_plan.boundary_neighbors.size() == 1 &&
                                               smooth_plan.boundary_neighbors.front().id == coarse_id;
    log_info("terrain streaming self-check: smooth plan found exactly the coarse -X neighbor = {} (expect true)",
             found_exactly_coarse_neighbor);

    world missing_neighbor_world(seed);
    static_cast<void>(missing_neighbor_world.get_or_create_chunk(fine_id));
    const chunk           missing_neighbor_fine = *missing_neighbor_world.try_get_chunk(fine_id);
    const mesh_build_plan incomplete_plan       = plan_mesh_build(fine_id,
                                                                  missing_neighbor_fine,
                                                                  terrain_render::terrain_mesh_algorithm::smooth,
                                                                  should_render,
                                                                  missing_neighbor_world);
    log_info("terrain streaming self-check: absent coarse snapshot blocks fine plan = {} (expect true)",
             !incomplete_plan.inputs_available);

    std::unordered_set<chunk_id, chunk_id::hasher> active_ids;
    const bool                                     blocked_before_neighbor_active = !dependencies_satisfied(smooth_plan, active_ids);
    active_ids.insert(unrelated_id);
    const bool still_blocked_by_wrong_neighbor = !dependencies_satisfied(smooth_plan, active_ids);
    active_ids.insert(coarse_id);
    const bool unblocked_once_neighbor_active = dependencies_satisfied(smooth_plan, active_ids);
    log_info("terrain streaming self-check: dependency gate blocks until coarse_id active = {}, {}, {} "
             "(expect true, true, true)",
             blocked_before_neighbor_active,
             still_blocked_by_wrong_neighbor,
             unblocked_once_neighbor_active);

    // Cubic mode's empty dependency list must pass the gate unconditionally, with nothing active.
    log_info("terrain streaming self-check: cubic plan gate with nothing active = {} (expect true)",
             dependencies_satisfied(cubic_plan, {}));

    // A coarsest-possible chunk (LOD15) has nothing coarser to depend on, so it must always find
    // zero neighbors and pass the gate immediately -- this is what stops any dependency chain from
    // growing unboundedly and guarantees convergence within at most 15 LOD levels.
    const chunk_id    root_id{.lod = 15, .z = 0, .y = 0, .x = 0};
    should_render_map root_should_render{
        {root_id, 0.0}
    };
    static_cast<void>(sample_world.get_or_create_chunk(root_id));
    const chunk           root_chunk = *sample_world.try_get_chunk(root_id);
    const mesh_build_plan root_plan  = plan_mesh_build(
        root_id,
        root_chunk,
        terrain_render::terrain_mesh_algorithm::smooth,
        root_should_render,
        sample_world);
    log_info("terrain streaming self-check: LOD15 root has {} dependencies and gate={} (expect 0, true)",
             root_plan.boundary_neighbors.size(),
             dependencies_satisfied(root_plan, {}));

    // Toggling the algorithm must change the signature even though nothing about the chunk's own
    // data changed -- this is the entire mechanism that makes an F5 press force a clean rebuild.
    log_info("terrain streaming self-check: cubic vs smooth signature differ = {} (expect true)",
             cubic_plan.signature != smooth_plan.signature);

    log_info("terrain streaming self-check: done");
}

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
    const auto& final_cover = interest.render_chunks();

    // Material changes do not invalidate or rebuild meshes. Staged meshes have no scene object and
    // pick up the current material only when their cover transaction commits.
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

    // Every call site below needs "what would id's mesh look like right now" -- the pending-result
    // validity check, every transaction target's readiness, and the submission loop all ask the
    // same question about the same should_render/world snapshot, so compute it once per id and
    // reuse it instead of re-running the 26-direction probe three times per chunk per call.
    std::unordered_map<chunk_id, std::optional<mesh_build_plan>, chunk_id::hasher> plan_cache;
    const auto                                                                     get_plan =
        [&](chunk_id id) -> const std::optional<mesh_build_plan>& {
        auto [it, inserted] = plan_cache.try_emplace(id);
        if (inserted) {
            if (const std::optional<terrain_system::chunk> current = world.try_get_chunk(id)) {
                mesh_build_plan plan = plan_mesh_build(id, *current, m_algorithm, should_render, world);
                if (plan.inputs_available)
                    it->second = std::move(plan);
            }
        }
        return it->second;
    };

    std::vector<pending_result> completed;
    {
        std::scoped_lock lock(m_pending_mutex);
        for (auto it = m_pending.begin(); it != m_pending.end();) {
            render_asset_state upload_state = render_asset_state::missing;
            if (!it->is_empty && it->ticket)
                upload_state = engine.poll_primary_mesh_upload(it->ticket).state;
            const bool done = mesh_upload_attempt_finished(it->is_empty, it->ticket, upload_state);
            if (done) {
                completed.push_back(*it);
                it = m_pending.erase(it);
            } else {
                ++it;
            }
        }
    }

    for (const pending_result& result : completed) {
        m_in_flight.erase(result.id);
        if (!result.is_empty && !result.ticket)
            continue;
        const bool  is_desired  = should_render.contains(result.id);
        const auto& plan        = is_desired ? get_plan(result.id) : std::optional<mesh_build_plan>{};
        const bool  still_valid = plan.has_value() && plan->signature == result.signature;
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
            tracked.staged_signature = result.signature;
            tracked.staged_ready     = true;
            tracked.staged_empty     = true;
            tracked.has_staged_mesh  = false;
            continue;
        }

        const primary_mesh_upload_result upload = engine.take_primary_mesh_upload_result(result.ticket);
        if (upload.state != render_asset_state::ready || !upload.mesh)
            continue;
        if (tracked.has_staged_mesh)
            engine.destroy_primary_mesh(tracked.staged_mesh_handle);
        tracked.staged_mesh_handle = upload.mesh;
        tracked.staged_signature   = result.signature;
        tracked.staged_ready       = true;
        tracked.staged_empty       = false;
        tracked.has_staged_mesh    = true;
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
        tracked.active           = false;
        tracked.active_signature = 0;
    };
    const auto destroy_staged = [&](tracked_chunk& tracked) {
        if (tracked.has_staged_mesh)
            engine.destroy_primary_mesh(tracked.staged_mesh_handle);
        tracked.has_staged_mesh  = false;
        tracked.staged_ready     = false;
        tracked.staged_empty     = false;
        tracked.staged_signature = 0;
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

        tracked.active           = true;
        tracked.active_signature = tracked.staged_signature;
        tracked.has_staged_mesh  = false;
        tracked.staged_ready     = false;
        tracked.staged_empty     = false;
        tracked.staged_signature = 0;
    };

    for (auto it = m_tracked.begin(); it != m_tracked.end();) {
        if (it->second.active || should_render.contains(it->first)) {
            ++it;
            continue;
        }
        destroy_staged(it->second);
        it = m_tracked.erase(it);
    }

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
        uint64_t signature;
    };
    struct transaction_state {
        replacement_group             group;
        std::vector<desired_revision> revisions;
        bool                          needs_change{};
        bool                          ready{true};
        bool                          commit{};
    };

    // Inspect every group, including changed active chunks whose replacement is not staged yet.
    // Those not-yet-ready entries are what keep an already-staged coarse dependency from committing
    // one frame before all of its fine dependents. Stable, current groups fall out below because
    // needs_change remains false.
    std::vector<transaction_state> transactions;
    transactions.reserve(groups.size());
    for (auto& [region, group] : groups) {
        transaction_state transaction{.group = std::move(group)};
        transaction.needs_change = !transaction.group.removals.empty();
        transaction.revisions.reserve(transaction.group.targets.size());
        for (chunk_id id : transaction.group.targets) {
            const auto& plan = get_plan(id);
            if (!plan) {
                transaction.needs_change = true;
                transaction.ready        = false;
                continue;
            }
            const auto tracked        = m_tracked.find(id);
            const bool active_ready   = tracked != m_tracked.end() && tracked->second.active &&
                                        tracked->second.active_signature == plan->signature;
            const bool staged_ready   = tracked != m_tracked.end() && tracked->second.staged_ready &&
                                        tracked->second.staged_signature == plan->signature;
            transaction.needs_change |= !active_ready;
            transaction.ready        &= active_ready || staged_ready;
            transaction.revisions.push_back({id, plan->signature});
        }
        if (transaction.needs_change)
            transactions.push_back(std::move(transaction));
    }

    // A fine transition mesh and the exact coarse revision whose boundary it sampled form one
    // visibility transaction. Waiting for the coarse mesh to commit first works on initial load,
    // but creates the opposite problem on an edit/rebuild: the new coarse mesh is briefly shown
    // beside the old fine mesh. Connect those replacement transactions and commit the whole local
    // dependency component in one update. Dependencies point strictly toward coarser LODs, so the
    // semantic graph cannot cycle (the union below only finds each atomic commit component).
    std::unordered_map<chunk_id, size_t, chunk_id::hasher> transaction_for_target;
    for (size_t transaction_index = 0; transaction_index < transactions.size(); ++transaction_index)
        for (chunk_id target : transactions[transaction_index].group.targets)
            transaction_for_target.emplace(target, transaction_index);

    std::vector<size_t> component_parent(transactions.size());
    for (size_t i = 0; i < component_parent.size(); ++i)
        component_parent[i] = i;
    const auto find_component = [&](size_t index) {
        size_t root = index;
        while (component_parent[root] != root)
            root = component_parent[root];
        while (component_parent[index] != index) {
            const size_t next       = component_parent[index];
            component_parent[index] = root;
            index                   = next;
        }
        return root;
    };
    const auto join_components = [&](size_t a, size_t b) {
        a = find_component(a);
        b = find_component(b);
        if (a != b)
            component_parent[b] = a;
    };

    for (size_t transaction_index = 0; transaction_index < transactions.size(); ++transaction_index) {
        transaction_state& transaction = transactions[transaction_index];
        for (const desired_revision& revision : transaction.revisions) {
            const auto& plan = get_plan(revision.id);
            if (!plan) {
                transaction.ready = false;
                continue;
            }
            for (const terrain_render::smooth_boundary_neighbor& neighbor : plan->boundary_neighbors) {
                const auto& neighbor_plan  = get_plan(neighbor.id);
                const auto  tracked        = m_tracked.find(neighbor.id);
                const bool  active_current = neighbor_plan && tracked != m_tracked.end() &&
                                             tracked->second.active &&
                                             tracked->second.active_signature == neighbor_plan->signature;
                if (active_current)
                    continue;

                const auto neighbor_transaction = transaction_for_target.find(neighbor.id);
                if (neighbor_transaction == transaction_for_target.end()) {
                    transaction.ready = false;
                    continue;
                }
                join_components(transaction_index, neighbor_transaction->second);
            }
        }
    }

    std::vector<bool> component_ready(transactions.size(), true);
    for (size_t i = 0; i < transactions.size(); ++i) {
        const size_t component     = find_component(i);
        component_ready[component] = component_ready[component] && transactions[i].ready;
    }
    for (size_t i = 0; i < transactions.size(); ++i)
        transactions[i].commit = component_ready[find_component(i)];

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
            if (tracked.staged_ready && tracked.staged_signature == revision.signature)
                commit_staged(revision.id, tracked);
            else if (tracked.staged_ready)
                destroy_staged(tracked);
        }
    }

    std::vector<std::pair<chunk_id, double>> ordered(should_render.begin(), should_render.end());
    std::sort(ordered.begin(), ordered.end(), [](const auto& a, const auto& b) { return a.second < b.second; });

    size_t submitted = 0;
    for (const auto& [id, distance] : ordered) {
        if (submitted >= k_max_submissions_per_call || m_in_flight.size() >= k_max_mesh_in_flight)
            break;
        if (m_in_flight.contains(id))
            continue;

        const auto& plan = get_plan(id);
        if (!plan)
            continue;
        const std::optional<terrain_system::chunk> source = world.try_get_chunk(id);
        if (!source)
            continue;
        auto tracked = m_tracked.find(id);
        if (tracked != m_tracked.end()) {
            const bool active_ready = tracked->second.active && tracked->second.active_signature == plan->signature;
            const bool staged_ready = tracked->second.staged_ready &&
                                      tracked->second.staged_signature == plan->signature;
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
        const uint64_t                               signature = plan->signature;
        const terrain_render::terrain_mesh_algorithm algorithm = m_algorithm;
        terrain_render::terrain_mesh_input           input{.self_id            = id,
                                                           .self               = *source,
                                                           .boundary_neighbors = plan->boundary_neighbors};
        workers.submit([this, &engine, id, signature, algorithm, input = std::move(input)]() mutable {
            cpu_mesh       mesh = terrain_render::build_terrain_mesh(input, id.lod, algorithm);
            pending_result result{.id        = id,
                                  .signature = signature,
                                  .is_empty  = mesh.vertices().wz_empty()};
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
}
