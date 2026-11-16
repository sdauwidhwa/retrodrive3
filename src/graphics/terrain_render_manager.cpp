#include "graphics/terrain_render_manager.hpp"

#include "core/frame_work_budget.hpp"
#include "gameplay/terrain_cover.hpp"
#include "graphics/cpu/mesh.hpp"
#include "graphics/graphics_asset_manager.hpp"
#include "graphics/render_scene.hpp"
#include "graphics/renderer.hpp"
#include "graphics/terrain_mesh.hpp"
#include "log/log.hpp"
#include "perf/zone_marker.hpp"

namespace {

using terrain_system::chunk_id;
using should_render_map = terrain_system::chunk_distance_map;
using mesh_build_plan   = terrain_render::detail::mesh_build_plan;

constexpr size_t k_max_mesh_in_flight = 64;

// Renderer upload priorities are not constrained to the worker pool's 0-15 range. Quantizing
// distance to metres keeps the value stable under tiny camera motion while preserving the same
// nearest-first policy used for CPU admission; larger values execute first, so distance is negated.
[[nodiscard]] auto terrain_upload_priority(double distance) noexcept -> int32_t {
    if (!std::isfinite(distance))
        return std::numeric_limits<int32_t>::min();
    const double whole_metres = std::clamp(std::floor(std::max(0.0, distance)),
                                           0.0,
                                           static_cast<double>(std::numeric_limits<int32_t>::max()));
    return -static_cast<int32_t>(whole_metres);
}

// An invalid ticket means the renderer rejected admission (normally because its CPU upload
// backlog is full). Treat that as a finished, unsuccessful attempt so update() releases the
// chunk's in-flight slot and may retry later. A missing record for a previously valid ticket is
// terminal for the same reason: there is no upload left that could ever become ready.
[[nodiscard]] constexpr auto mesh_upload_attempt_finished(bool                is_empty,
                                                          async_upload_ticket ticket,
                                                          render_asset_state  state) noexcept -> bool {
    return is_empty || ticket.value == 0 || state == render_asset_state::missing ||
           state == render_asset_state::ready || state == render_asset_state::failed;
}

static_assert(mesh_upload_attempt_finished(false, {}, render_asset_state::queued));
static_assert(mesh_upload_attempt_finished(false, {.value = 1}, render_asset_state::missing));
static_assert(!mesh_upload_attempt_finished(false, {.value = 1}, render_asset_state::queued));
static_assert(!mesh_upload_attempt_finished(false, {.value = 1}, render_asset_state::uploading));
static_assert(mesh_upload_attempt_finished(false, {.value = 1}, render_asset_state::ready));
static_assert(mesh_upload_attempt_finished(false, {.value = 1}, render_asset_state::failed));

// Mesh-plan ownership probes sit immediately outside a chunk's faces, edges, and corners. A cover
// membership change can therefore affect a retained chunk's plan only when the changed region
// touches that chunk (closed AABB intersection). Work in LOD0 chunk coordinates so this test stays
// exact and does not inherit floating-point precision from world-space metre conversion.
[[nodiscard]] constexpr auto closed_axis_intersects(int64_t  a_min,
                                                    uint64_t a_span,
                                                    int64_t  b_min,
                                                    uint64_t b_span) noexcept -> bool {
    // Unsigned subtraction gives the exact non-negative distance after the signed comparison,
    // including coordinates on opposite sides of zero, without risking signed overflow.
    if (a_min <= b_min)
        return static_cast<uint64_t>(b_min) - static_cast<uint64_t>(a_min) <= a_span;
    return static_cast<uint64_t>(a_min) - static_cast<uint64_t>(b_min) <= b_span;
}

[[nodiscard]] constexpr auto chunk_regions_touch(chunk_id a, chunk_id b) noexcept -> bool {
    const uint64_t a_span = uint64_t{1} << a.lod;
    const uint64_t b_span = uint64_t{1} << b.lod;
    return closed_axis_intersects(a.x, a_span, b.x, b_span) &&
           closed_axis_intersects(a.y, a_span, b.y, b_span) &&
           closed_axis_intersects(a.z, a_span, b.z, b_span);
}

static_assert(chunk_regions_touch({.lod = 0, .z = 0, .y = 0, .x = 2},
                                  {.lod = 1, .z = 0, .y = 0, .x = 0}));
static_assert(chunk_regions_touch({.lod = 0, .z = 2, .y = 2, .x = 2},
                                  {.lod = 1, .z = 0, .y = 0, .x = 0}));
static_assert(!chunk_regions_touch({.lod = 0, .z = 3, .y = 2, .x = 2},
                                   {.lod = 1, .z = 0, .y = 0, .x = 0}));

[[nodiscard]] constexpr auto cover_changes_affect_mesh_plan(
    chunk_id                                  id,
    terrain_render::terrain_mesh_algorithm    algorithm,
    std::span<const terrain_system::chunk_id> changed_regions) noexcept -> bool {
    if (algorithm != terrain_render::terrain_mesh_algorithm::smooth)
        return false;
    return std::ranges::any_of(changed_regions, [&](chunk_id changed) {
        // Smooth plans ignore same/finer owners; only a changed coarser region can appear in or
        // disappear from boundary_neighbors.
        return changed.lod > id.lod && chunk_regions_touch(id, changed);
    });
}

constexpr std::array k_touching_coarse_change{
    chunk_id{.lod = 1, .z = 0, .y = 0, .x = 0},
};
constexpr std::array k_remote_coarse_change{
    chunk_id{.lod = 1, .z = 100, .y = 100, .x = 100},
};
static_assert(cover_changes_affect_mesh_plan({.lod = 0, .z = 0, .y = 0, .x = 2},
                                             terrain_render::terrain_mesh_algorithm::smooth,
                                             k_touching_coarse_change));
static_assert(!cover_changes_affect_mesh_plan({.lod = 0, .z = 0, .y = 0, .x = 2},
                                              terrain_render::terrain_mesh_algorithm::cubic,
                                              k_touching_coarse_change));
static_assert(!cover_changes_affect_mesh_plan({.lod = 0, .z = 0, .y = 0, .x = 2},
                                              terrain_render::terrain_mesh_algorithm::smooth,
                                              k_remote_coarse_change));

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
    perf_zone_cpu                              zone("terrain:vertex_conversion");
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
    perf_zone_cpu   zone("terrain:boundary_plan");
    mesh_build_plan plan;
    plan.signature = hash_mix64(hash_mix64(static_cast<uint64_t>(algorithm)) ^ hash_mix64(self.m_version));
    if (algorithm != terrain_render::terrain_mesh_algorithm::smooth || self.m_content != terrain_system::chunk_content::surface || !self.m_surface)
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
    chunk fine_chunk                 = *sample_world.try_get_chunk(fine_id);
    // Explicit surface fixture: procedural data here may be uniform and need no mesh dependencies.
    fine_chunk.m_content             = terrain_system::chunk_content::surface;
    fine_chunk.m_surface             = std::make_shared<terrain_system::chunk_surface_data>();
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
    chunk missing_neighbor_fine           = *missing_neighbor_world.try_get_chunk(fine_id);
    missing_neighbor_fine.m_content       = terrain_system::chunk_content::surface;
    missing_neighbor_fine.m_surface       = fine_chunk.m_surface;
    const mesh_build_plan incomplete_plan = plan_mesh_build(fine_id,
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

    if (!found_exactly_coarse_neighbor || incomplete_plan.inputs_available || !blocked_before_neighbor_active || !still_blocked_by_wrong_neighbor || !unblocked_once_neighbor_active)
        throw std::runtime_error("terrain streaming dependency check failed");

    // Drive the real asynchronous scheduler without creating a Vulkan device: uniform chunks
    // stage empty geometry immediately, exercising handoffs, budgets, and settled-state behavior.
    renderer               engine;
    render_scene           scene;
    terrain_render_manager manager;
    thread_pool            workers{2, 0, 15};
    chunk_id               parent{.lod = 1, .z = 0, .y = 0, .x = 0};
    bool                   uniform = false;
    for (int attempt = 0; attempt < 16 && !uniform; ++attempt) {
        parent.x = attempt * 4;
        uniform  = sample_world.get_or_create_chunk(parent).m_content != terrain_system::chunk_content::surface;
        for (const auto child : parent.get_childs())
            uniform &= sample_world.get_or_create_chunk(child).m_content != terrain_system::chunk_content::surface;
    }
    if (!uniform)
        throw std::runtime_error("no uniform streaming test region found");
    terrain_system::chunk_distance_map cover{
        {parent, 0}
    };
    uint64_t revision = 1;
    manager.set_work_limits({.main_thread_time = std::chrono::microseconds{1000}, .completions = 1, .submissions = 1, .commits = 1, .empty_stages = 1});
    const auto step         = [&] { manager.update_streaming(engine, scene, workers, sample_world, cover, &manager, revision, revision); };
    const auto active_count = [&] { return std::ranges::count_if(manager.m_tracked, [](const auto& entry) { return entry.second.active; }); };
    const auto settle       = [&](size_t expected) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{3};
        for (;;) {
            step();
            const auto parent_it     = manager.m_tracked.find(parent);
            const bool parent_active = parent_it != manager.m_tracked.end() && parent_it->second.active;
            size_t     children      = 0;
            for (const auto child : parent.get_childs()) {
                const auto it  = manager.m_tracked.find(child);
                children      += it != manager.m_tracked.end() && it->second.active;
            }
            if ((parent_active && children) || (children && children != 8))
                throw std::runtime_error("terrain handoff exposed a partial/overlapping octree cover");
            if (active_count() == static_cast<ptrdiff_t>(expected) && !manager.m_preparing && !manager.m_replan_requested && manager.m_dirty_components.empty() && manager.m_prepared && manager.m_prepared->next_job == manager.m_prepared->jobs.size())
                break;
            if (std::chrono::steady_clock::now() >= deadline)
                throw std::runtime_error("incremental terrain scheduler did not converge");
            std::this_thread::sleep_for(std::chrono::milliseconds{1});
        }
    };
    settle(1);
    cover.clear();
    for (const auto child : parent.get_childs())
        cover.emplace(child, 0);
    ++revision;
    settle(8);
    cover.clear();
    cover.emplace(parent, 0);
    ++revision;
    settle(1);
    const auto preparations = manager.m_preparation_count;
    const auto idle_begin   = std::chrono::steady_clock::now();
    for (int frame = 0; frame < 1000; ++frame)
        step();
    const double idle_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - idle_begin).count() / 1000.0;
    if (manager.m_preparation_count != preparations || !manager.m_in_flight.empty())
        throw std::runtime_error("settled terrain rebuilt plans or scheduled empty mesh tasks");
    manager.set_work_limits({.main_thread_time = std::chrono::microseconds{0}});
    cover.clear();
    ++revision;
    step();
    if (active_count() != 1)
        throw std::runtime_error("zero terrain budget did not pause streaming work");
    manager.set_work_limits({});
    settle(0);
    // A result for a released/replaced consumer must not publish into a different interest.
    terrain_render_manager::preparation_input stale_input;
    stale_input.final_cover.emplace_back(parent, 0);
    stale_input.interest_key       = &cover;
    stale_input.selection_revision = revision;
    stale_input.active_revision    = manager.m_active_revision;
    stale_input.algorithm          = manager.m_algorithm;
    manager.m_prepared_result      = manager.prepare_streaming(std::move(stale_input), sample_world);
    manager.m_preparing            = true;
    cover.emplace(parent, 0);
    ++revision;
    step();
    if (active_count() != 0)
        throw std::runtime_error("superseded preparation changed the active terrain cover");
    settle(1);
    // Continuous camera movement advances revisions while preparation is running. A lagging
    // plan for the same consumer remains useful; rejecting every revision would starve streaming.
    manager.m_prepared.reset();
    manager.m_dirty_components.clear();
    manager.m_replan_requested = true;
    const auto before_movement = manager.m_preparation_count;
    for (int frame = 0; frame < 32; ++frame) {
        ++revision;
        step();
        std::this_thread::sleep_for(std::chrono::milliseconds{1});
    }
    if (manager.m_preparation_count == before_movement || active_count() != 1)
        throw std::runtime_error("moving interest starved terrain preparation");
    settle(1);
    // Rejected upload admission releases its in-flight slot and leaves the active fallback intact.
    manager.m_in_flight.insert(parent);
    manager.m_pending.push_back({.id = parent, .signature = 0, .is_empty = false, .ticket = {}});
    step();
    settle(1);
    if (!manager.m_in_flight.empty())
        throw std::runtime_error("failed upload leaked a terrain mesh slot");
    workers.shutdown();
    const auto              begin = frame_work_budget::clock::time_point{};
    const frame_work_budget deadline(std::chrono::microseconds{10}, begin);
    if (deadline.wz_expired(begin + std::chrono::microseconds{9}) || !deadline.wz_expired(begin + std::chrono::microseconds{10}))
        throw std::runtime_error("CPU frame deadline boundary check failed");
    fmt::print("Streaming scheduler: atomic refine/coarsen, zero budget, empty-job elision, settled cache passed; idle {:.6f} ms/update\n", idle_ms);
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

auto terrain_render_manager::prepare_streaming(preparation_input input, const terrain_system::world& world) -> std::unique_ptr<prepared_cover> {
    perf_zone_cpu                                                 zone("terrain:prepare_streaming");
    const auto                                                    m_algorithm = input.algorithm;
    terrain_system::chunk_distance_map                            final_cover(input.final_cover.begin(), input.final_cover.end());
    std::unordered_map<chunk_id, tracked_chunk, chunk_id::hasher> m_tracked(input.tracked.begin(), input.tracked.end());
    terrain_system::chunk_id_set                                  m_in_flight(input.in_flight.begin(), input.in_flight.end());
    // Converge toward the partition's ready cover one octree level at a time. If generation gets
    // far ahead of meshing, jumping directly from an active LOD15 parent to thousands of final
    // descendants would make the atomic handoff wait for the whole root. Immediate children keep
    // each replacement transaction bounded to eight meshes while preserving a complete cover.
    std::optional<perf_zone_cpu>                                  phase;
    phase.emplace("terrain:mesh_cover_selection", std::source_location::current());
    if (m_cached_final_cover != final_cover) {
        m_cached_final_cover     = final_cover;
        m_cached_final_ancestors = terrain_system::make_ancestor_closure(final_cover);
    }
    const auto& final_ancestors = m_cached_final_ancestors;

    terrain_system::chunk_distance_map should_render;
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
    terrain_system::chunk_id_set pending_anchors = m_in_flight;
    for (const auto& [id, tracked] : m_tracked)
        if (!tracked.active && tracked.staged_ready)
            pending_anchors.insert(id);

    // A pending fallback must never displace an already active overlapping cover. This occurs
    // when movement reverses while a coarsening mesh is still uploading: the old logic anchored
    // that coarse result on top of its active descendants and could commit both covers.
    terrain_system::chunk_id_set active_ancestors;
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

    const terrain_system::chunk_id_set selected_ancestors =
        terrain_system::make_ancestor_set(should_render);
    for (const auto& [id, distance] : final_cover) {
        const bool has_selected_ancestor   = terrain_system::contains_ancestor(should_render, id);
        const bool has_selected_descendant = selected_ancestors.contains(id);
        if (!has_selected_ancestor && !has_selected_descendant)
            should_render.emplace(id, distance);
    }

    // Neighbor ownership depends on cover membership, not continuously changing distance. Diff the
    // membership and retain every cached plan whose chunk cannot possibly observe that diff at one
    // of its 26 exterior probes. The old all-or-nothing invalidation made one octree handoff rebuild
    // plans for the entire visible cover; during streaming that repeated thousands of world lookups
    // and owner probes every frame. Cubic plans never borrow neighbor data and only need removal
    // when their own chunk leaves the cover.
    phase.emplace("terrain:mesh_plan_invalidation", std::source_location::current());
    std::vector<chunk_id> changed_cover_regions;
    changed_cover_regions.reserve(m_mesh_plan_cover.size() + should_render.size());
    for (chunk_id id : m_mesh_plan_cover)
        if (!should_render.contains(id))
            changed_cover_regions.push_back(id);
    for (const auto& [id, distance] : should_render)
        if (!m_mesh_plan_cover.contains(id))
            changed_cover_regions.push_back(id);

    if (!changed_cover_regions.empty()) {
        for (auto cached = m_mesh_plan_cache.begin(); cached != m_mesh_plan_cache.end();) {
            const bool left_cover                        = !should_render.contains(cached->first);
            const bool smooth_neighbor_ownership_changed = cached->second.source.m_content == terrain_system::chunk_content::surface &&
                                                           cover_changes_affect_mesh_plan(cached->first,
                                                                                          cached->second.algorithm,
                                                                                          changed_cover_regions);
            if (left_cover || smooth_neighbor_ownership_changed)
                cached = m_mesh_plan_cache.erase(cached);
            else
                ++cached;
        }

        m_mesh_plan_cover.clear();
        m_mesh_plan_cover.reserve(should_render.size());
        for (const auto& [id, distance] : should_render)
            m_mesh_plan_cover.insert(id);
    }

    phase.reset();
    terrain_system::chunk_id_set unavailable_plans;
    const auto                   get_plan = [&](chunk_id id) -> const mesh_build_plan* {
        if (unavailable_plans.contains(id))
            return nullptr;

        const std::optional<terrain_system::chunk> current = world.try_get_chunk(id);
        if (!current) {
            m_mesh_plan_cache.erase(id);
            unavailable_plans.insert(id);
            return nullptr;
        }

        if (const auto cached = m_mesh_plan_cache.find(id); cached != m_mesh_plan_cache.end()) {
            bool current_inputs = cached->second.algorithm == m_algorithm &&
                                  cached->second.self_version == current->m_version;
            for (const terrain_render::smooth_boundary_neighbor& neighbor : cached->second.plan.boundary_neighbors) {
                const std::optional<terrain_system::chunk> neighbor_current  = world.try_get_chunk(neighbor.id);
                current_inputs                                              &= neighbor_current && neighbor_current->m_version == neighbor.snapshot.m_version;
                if (!current_inputs)
                    break;
            }
            if (current_inputs)
                return &cached->second.plan;
            m_mesh_plan_cache.erase(cached);
        }

        mesh_build_plan plan = plan_mesh_build(id, *current, m_algorithm, should_render, world);
        if (!plan.inputs_available) {
            unavailable_plans.insert(id);
            return nullptr;
        }
        const auto [cached, inserted] = m_mesh_plan_cache.emplace(
            id,
            cached_mesh_build_plan{.plan         = std::move(plan),
                                   .algorithm    = m_algorithm,
                                   .self_version = current->m_version,
                                   .source       = *current});
        return &cached->second.plan;
    };

    if (!changed_cover_regions.empty() || m_groups_active_revision != input.active_revision) {
        m_cached_groups.clear();
        auto& groups = m_cached_groups;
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

        m_cached_retire.clear();
        auto& retire_immediately = m_cached_retire;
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
        for (const auto& [id, tracked] : m_tracked)
            if (!tracked.active && !should_render.contains(id))
                m_cached_retire.push_back(id);
        m_groups_active_revision = input.active_revision;
    }
    const auto& groups = m_cached_groups;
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
    for (const auto& [region, group] : groups) {
        transaction_state transaction{.group = group};
        transaction.needs_change = !transaction.group.removals.empty();
        transaction.revisions.reserve(transaction.group.targets.size());
        for (chunk_id id : transaction.group.targets) {
            const mesh_build_plan* plan = get_plan(id);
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
            const mesh_build_plan* plan = get_plan(revision.id);
            if (!plan) {
                transaction.ready = false;
                continue;
            }
            for (const terrain_render::smooth_boundary_neighbor& neighbor : plan->boundary_neighbors) {
                const mesh_build_plan* neighbor_plan  = get_plan(neighbor.id);
                const auto             tracked        = m_tracked.find(neighbor.id);
                const bool             active_current = neighbor_plan && tracked != m_tracked.end() &&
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



    auto result                = std::make_unique<prepared_cover>();
    result->interest_key       = input.interest_key;
    result->active_revision    = input.active_revision;
    result->selection_revision = input.selection_revision;
    result->algorithm          = input.algorithm;
    result->retire             = m_cached_retire;
    result->targets.reserve(should_render.size());
    result->target_indices.reserve(should_render.size());
    for (const auto& [id, distance] : should_render) {
        const auto* plan  = get_plan(id);
        const auto  index = result->targets.size();
        result->target_indices.emplace(id, index);
        result->targets.push_back({.id = id, .distance = distance, .plan = plan ? *plan : mesh_build_plan{.inputs_available = false}, .source = plan ? std::optional<terrain_system::chunk>{m_mesh_plan_cache.at(id).source} : std::nullopt});
        if (!plan)
            continue;
        const auto tracked = m_tracked.find(id);
        if (tracked == m_tracked.end() || ((!tracked->second.active || tracked->second.active_signature != plan->signature) && (!tracked->second.staged_ready || tracked->second.staged_signature != plan->signature)))
            result->jobs.push_back(index);
    }
    std::sort(result->jobs.begin(), result->jobs.end(), [&](size_t a, size_t b) { return result->targets[a].distance < result->targets[b].distance; });
    constexpr size_t no_component = std::numeric_limits<size_t>::max();
    result->component_for_target.assign(result->targets.size(), no_component);
    std::unordered_map<size_t, size_t> components;
    for (size_t i = 0; i < transactions.size(); ++i) {
        const auto root        = find_component(i);
        auto [entry, inserted] = components.try_emplace(root, result->components.size());
        if (inserted)
            result->components.emplace_back();
        auto& component = result->components[entry->second];
        for (const auto id : transactions[i].group.targets) {
            const auto target = result->target_indices.at(id);
            component.targets.push_back(target);
            result->component_for_target[target] = entry->second;
        }
        component.removals.insert(component.removals.end(), transactions[i].group.removals.begin(), transactions[i].group.removals.end());
    }
    return result;
}

auto terrain_render_manager::update(renderer&                                             engine,
                                    render_scene&                                         scene,
                                    thread_pool&                                          workers,
                                    const terrain_system::world&                          world,
                                    const terrain_system::world_partition::interest_view& interest) -> void {
    perf_zone_cpu zone("terrain:client_mesh_update");

    // Material changes do not invalidate or rebuild meshes. Existing objects only need rewriting
    // after the visualization mode changes; newly committed objects select the current material in
    // commit_staged below.
    if (m_materials_dirty) {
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
        m_materials_dirty = false;
    }

    update_streaming(engine, scene, workers, world, interest.data_ready_chunks(), &interest, interest.revision(), interest.selection_revision());
}

auto terrain_render_manager::target_is_current(const prepared_target& target, const terrain_system::world& world) const -> bool {
    if (!target.source || !target.plan.inputs_available)
        return false;
    const auto source = world.try_get_chunk(target.id);
    if (!source || source->m_version != target.source->m_version)
        return false;
    for (const auto& neighbor : target.plan.boundary_neighbors) {
        const auto current = world.try_get_chunk(neighbor.id);
        if (!current || current->m_version != neighbor.snapshot.m_version)
            return false;
    }
    return true;
}

auto terrain_render_manager::wake_component(size_t target) -> void {
    if (!m_prepared || target >= m_prepared->component_for_target.size())
        return;
    const auto component = m_prepared->component_for_target[target];
    if (component >= m_prepared->components.size())
        return;
    auto& value = m_prepared->components[component];
    if (!value.queued && !value.committed) {
        value.queued = true;
        m_dirty_components.push_back(component);
    }
}

auto terrain_render_manager::update_streaming(renderer& engine, render_scene& scene, thread_pool& workers, const terrain_system::world& world, const terrain_system::chunk_distance_map& final_cover, const void* interest_key, uint64_t interest_revision, uint64_t selection_revision) -> void {
    const frame_work_budget budget(m_limits.main_thread_time);
    if (m_limits.main_thread_time <= std::chrono::microseconds::zero())
        return;
    const auto data_revision = world.data_revision();
    if (m_seen_interest != interest_key || m_seen_interest_revision != interest_revision || m_seen_data_revision != data_revision || m_seen_algorithm != m_algorithm) {
        m_replan_requested       = true;
        m_seen_interest          = interest_key;
        m_seen_interest_revision = interest_revision;
        m_seen_data_revision     = data_revision;
        m_seen_algorithm         = m_algorithm;
    }
    std::shared_ptr<prepared_cover> retired;
    {
        std::scoped_lock lock(m_pending_mutex);
        if (m_preparation_error) {
            m_preparing = false;
            std::rethrow_exception(std::exchange(m_preparation_error, {}));
        }
        if (m_prepared_result) {
            m_preparing = false;
            ++m_preparation_count;
            auto result = std::move(m_prepared_result);
            // Camera revisions may advance every frame. Keep useful lagging covers for this
            // consumer while a newer one prepares; immutable geometry is still valid in world space.
            if (result->active_revision == m_active_revision && result->interest_key == interest_key && result->algorithm == m_algorithm) {
                retired    = std::move(m_prepared);
                m_prepared = std::move(result);
                m_dirty_components.clear();
                for (size_t target = 0; target < m_prepared->targets.size(); ++target)
                    wake_component(target);
            } else {
                retired            = std::move(result);
                m_replan_requested = true;
            }
        }
    }
    // Large per-chunk maps must also be destroyed off the render thread. Replacing a prepared
    // cover otherwise reintroduces thousands of allocator frees into the main-thread deadline.
    if (retired)
        workers.submit([retired = std::move(retired)]() mutable { retired.reset(); }, 15, "terrain:release_plan");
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


    // Poll only the bounded set of actual mesh jobs. Unchanged terrain requires no cover scans,
    // plan checks, ancestor construction, or transaction reconstruction on the render thread.
    {
        perf_zone_cpu zone("terrain:mesh_completions");
        size_t        processed = 0;
        while (processed < m_limits.completions && !budget.wz_expired()) {
            std::optional<pending_result> finished;
            {
                std::scoped_lock lock(m_pending_mutex);
                for (auto it = m_pending.begin(); it != m_pending.end(); ++it) {
                    const auto state = it->is_empty || !it->ticket ? render_asset_state::missing : engine.poll_primary_mesh_upload(it->ticket).state;
                    if (mesh_upload_attempt_finished(it->is_empty, it->ticket, state)) {
                        finished = *it;
                        m_pending.erase(it);
                        break;
                    }
                }
            }
            if (!finished)
                break;
            ++processed;
            m_in_flight.erase(finished->id);
            const auto                 target  = m_prepared ? m_prepared->target_indices.find(finished->id) : decltype(m_prepared->target_indices)::iterator{};
            const bool                 desired = m_prepared && target != m_prepared->target_indices.end() && m_prepared->algorithm == m_algorithm;
            const bool                 current = desired && m_prepared->targets[target->second].plan.signature == finished->signature && target_is_current(m_prepared->targets[target->second], world);
            primary_mesh_upload_result upload;
            if (!finished->is_empty && finished->ticket)
                upload = engine.take_primary_mesh_upload_result(finished->ticket);
            if (!current || (!finished->is_empty && (upload.state != render_asset_state::ready || !upload.mesh))) {
                if (upload.mesh)
                    engine.destroy_primary_mesh(upload.mesh);
                m_replan_requested = true;
                continue;
            }
            auto& tracked = m_tracked[finished->id];
            destroy_staged(tracked);
            tracked.staged_signature   = finished->signature;
            tracked.staged_ready       = true;
            tracked.staged_empty       = finished->is_empty;
            tracked.staged_mesh_handle = upload.mesh;
            tracked.has_staged_mesh    = !finished->is_empty;
            wake_component(target->second);
        }
    }
    if (m_prepared && !m_preparing && m_prepared->algorithm == m_algorithm && m_prepared->interest_key == interest_key) {
        perf_zone_cpu zone("terrain:mesh_transactions");
        while (m_prepared->next_retire < m_prepared->retire.size() && !budget.wz_expired()) {
            const auto id = m_prepared->retire[m_prepared->next_retire++];
            if (const auto tracked = m_tracked.find(id); tracked != m_tracked.end()) {
                destroy_active(tracked->second);
                destroy_staged(tracked->second);
                m_tracked.erase(tracked);
                ++m_active_revision;
            }
        }
        size_t committed = 0;
        while (!m_dirty_components.empty() && committed < m_limits.commits && !budget.wz_expired()) {
            const auto index = m_dirty_components.front();
            m_dirty_components.pop_front();
            auto& component  = m_prepared->components[index];
            component.queued = false;
            if (component.committed)
                continue;
            bool ready = true;
            for (const auto target_index : component.targets) {
                const auto& target  = m_prepared->targets[target_index];
                const auto  tracked = m_tracked.find(target.id);
                if (!target_is_current(target, world)) {
                    ready              = false;
                    m_replan_requested = true;
                    break;
                }
                if (tracked == m_tracked.end() || ((!tracked->second.active || tracked->second.active_signature != target.plan.signature) && (!tracked->second.staged_ready || tracked->second.staged_signature != target.plan.signature))) {
                    ready = false;
                    break;
                }
            }
            if (ready) {
                for (const auto target_index : component.targets) {
                    const auto& target = m_prepared->targets[target_index];
                    for (const auto& neighbor : target.plan.boundary_neighbors) {
                        const auto neighbor_target = m_prepared->target_indices.find(neighbor.id);
                        if (neighbor_target == m_prepared->target_indices.end()) {
                            ready              = false;
                            m_replan_requested = true;
                            break;
                        }
                        const auto dependency     = neighbor_target->second;
                        const auto active         = m_tracked.find(neighbor.id);
                        const bool active_current = active != m_tracked.end() && active->second.active && active->second.active_signature == m_prepared->targets[dependency].plan.signature;
                        if (!active_current && m_prepared->component_for_target[dependency] != index) {
                            ready              = false;
                            m_replan_requested = true;
                            break;
                        }
                    }
                    if (!ready)
                        break;
                }
            }
            if (!ready)
                continue;
            // A connected coarse/fine replacement is indivisible. The time budget is cooperative:
            // finish this component, then yield; never display half of an LOD seam transaction.
            for (const auto id : component.removals) {
                if (const auto tracked = m_tracked.find(id); tracked != m_tracked.end()) {
                    destroy_active(tracked->second);
                    destroy_staged(tracked->second);
                    m_tracked.erase(tracked);
                }
            }
            for (const auto target_index : component.targets) {
                const auto& target  = m_prepared->targets[target_index];
                auto&       tracked = m_tracked.at(target.id);
                if (tracked.staged_ready && tracked.staged_signature == target.plan.signature)
                    commit_staged(target.id, tracked);
                else if (tracked.staged_ready)
                    destroy_staged(tracked);
            }
            component.committed = true;
            ++committed;
            ++m_active_revision;
            m_replan_requested = true;
        }
        size_t        submitted = 0, empty_staged = 0;
        perf_zone_cpu admission("terrain:mesh_admission");
        while (m_prepared->next_job < m_prepared->jobs.size() && !budget.wz_expired()) {
            const auto  index  = m_prepared->jobs[m_prepared->next_job++];
            const auto& target = m_prepared->targets[index];
            if (m_in_flight.contains(target.id))
                continue;
            const auto tracked = m_tracked.find(target.id);
            if (tracked != m_tracked.end() && ((tracked->second.active && tracked->second.active_signature == target.plan.signature) || (tracked->second.staged_ready && tracked->second.staged_signature == target.plan.signature)))
                continue;
            if (!target_is_current(target, world)) {
                m_replan_requested = true;
                continue;
            }
            // Uniform gameplay chunks have no surface geometry. Stage them immediately instead
            // of allocating thousands of empty tasks/upload records during coarse refinement.
            if (target.source->m_content != terrain_system::chunk_content::surface || !target.source->m_surface) {
                if (empty_staged >= m_limits.empty_stages) {
                    --m_prepared->next_job;
                    break;
                }
                ++empty_staged;
                auto& value = m_tracked[target.id];
                destroy_staged(value);
                value.staged_signature = target.plan.signature;
                value.staged_ready     = true;
                value.staged_empty     = true;
                wake_component(index);
                continue;
            }
            if (submitted >= m_limits.submissions || m_in_flight.size() >= k_max_mesh_in_flight) {
                --m_prepared->next_job;
                break;
            }
            ++submitted;
            m_in_flight.insert(target.id);
            terrain_render::terrain_mesh_input input{.self_id = target.id, .self = *target.source, .boundary_neighbors = target.plan.boundary_neighbors};
            const auto                         id              = target.id;
            const auto                         signature       = target.plan.signature;
            const auto                         algorithm       = m_algorithm;
            const auto                         upload_priority = terrain_upload_priority(target.distance);
            workers.submit([this, &engine, id, signature, algorithm, upload_priority, input = std::move(input)] {
                auto           mesh = terrain_render::build_terrain_mesh(input, id.lod, algorithm);
                pending_result result{.id = id, .signature = signature, .is_empty = mesh.vertices().wz_empty()};
                if (!result.is_empty) {
                    auto                  vertices     = to_primary_vertices(mesh);
                    const auto            mesh_indices = mesh.indices().indices();
                    std::vector<uint32_t> indices(mesh_indices.begin(), mesh_indices.end());
                    result.ticket = engine.queue_primary_mesh_upload(std::move(vertices), std::move(indices), upload_priority);
                }
                std::scoped_lock lock(m_pending_mutex);
                m_pending.push_back(result);
            },
                           15,
                           "terrain:mesh_task");
        }
    }
    if (m_replan_requested && !m_preparing && !budget.wz_expired()) {
        perf_zone_cpu     zone("terrain:mesh_preparation_snapshot");
        preparation_input input;
        input.interest_key = interest_key;
        input.final_cover.assign(final_cover.begin(), final_cover.end());
        input.tracked.assign(m_tracked.begin(), m_tracked.end());
        input.in_flight.assign(m_in_flight.begin(), m_in_flight.end());
        input.active_revision    = m_active_revision;
        input.selection_revision = selection_revision;
        input.algorithm          = m_algorithm;
        m_replan_requested       = false;
        m_preparing              = true;
        workers.submit([this, &world, input = std::move(input)]() mutable {
            try {
                auto             result = prepare_streaming(std::move(input), world);
                std::scoped_lock lock(m_pending_mutex);
                m_prepared_result = std::move(result);
            } catch (...) {
                std::scoped_lock lock(m_pending_mutex);
                m_preparation_error = std::current_exception();
            }
        },
                       15,
                       "terrain:prepare_task");
    }
}
