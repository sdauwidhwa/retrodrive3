#pragma once

#include "core/handle_pool.hpp"
#include "core/task_group.hpp"
#include "core/thread_pool.hpp"
#include "gameplay/terrain.hpp"
#include "graphics/render_common.hpp"
#include "graphics/terrain_mesh.hpp"

#include <deque>
#include <limits>
#include <mutex>
#include <unordered_set>

class renderer;
class render_scene;

namespace terrain_render {
namespace detail {
// Immutable inputs for one CPU mesh build plus the signature used to reject stale results. Smooth
// plans carry the exact coarser snapshots their boundary samples depend on; cubic plans carry none.
struct mesh_build_plan {
    std::vector<smooth_boundary_neighbor> boundary_neighbors;
    uint64_t                              signature{};
    bool                                  inputs_available{true};
};
} // namespace detail

// Exercises the streaming dependency discovery and initial-visibility invariants used by
// terrain_render_manager::update. Pure logic over chunk_id/world/should_render data, so it needs no
// renderer -- see terrain_render_manager.cpp for the scenarios it checks.
auto run_streaming_self_check(uint64_t seed) -> void;
} // namespace terrain_render

// Client-owned realization of one interest's data-ready octree cover. Chunk snapshots are cheap
// immutable values, so background meshing never reads live gameplay storage. Meshes stage outside
// the scene, and small octree subtrees switch covers atomically after every replacement is ready.
// A single worker prepares cached cover/dependency graphs; a cooperative main-thread budget
// stages completions and commits dirty connected groups. Version checks discard stale results
// without taking a long-lived world lock.
//
// Two independent mesh algorithms coexist (see terrain_mesh_algorithm): the cubic mesher needs no
// neighbor data at all, so its chunks can commit the instant their own mesh is ready. The smooth
// mesher borrows boundary data from coarser touching neighbors, so a chunk built that way may only
// go visible beside the exact borrowed revision. That revision is either already active or commits
// atomically with its fine dependents; otherwise the mismatch reads as a crack or overlap.
class terrain_render_manager {
public:
    auto close(renderer& engine, render_scene& scene) noexcept -> void;
    auto background_work() noexcept -> task_group& { return m_jobs; }
    struct work_limits {
        std::chrono::microseconds main_thread_time{2000};
        size_t                    completions{16};
        size_t                    submissions{16};
        size_t                    commits{64};
        size_t                    empty_stages{256};
    };
    auto set_work_limits(work_limits limits) noexcept -> void { m_limits = limits; }
    // Debug visualization: F4 calls this to switch every terrain object between its normal
    // material and a two-cycle LOD rainbow. Returns the new state for logging/UI.
    auto toggle_lod_coloring() noexcept -> bool {
        m_color_by_lod    = !m_color_by_lod;
        m_materials_dirty = true;
        return m_color_by_lod;
    }
    [[nodiscard]] auto lod_coloring_enabled() const noexcept -> bool { return m_color_by_lod; }

    // F5 calls this to switch every terrain chunk between the cubic and smooth mesher. Returns the
    // new mode for logging/UI. The switch itself needs no special handling here: it changes what
    // every chunk's build/commit signature hashes to (see plan_mesh_build), so the existing
    // staleness machinery discovers every chunk now needs rebuilding and streams the new mode in
    // exactly like any other content change.
    auto toggle_mesh_algorithm() noexcept -> terrain_render::terrain_mesh_algorithm {
        m_algorithm = m_algorithm == terrain_render::terrain_mesh_algorithm::cubic
                          ? terrain_render::terrain_mesh_algorithm::smooth
                          : terrain_render::terrain_mesh_algorithm::cubic;
        return m_algorithm;
    }
    [[nodiscard]] auto mesh_algorithm() const noexcept -> terrain_render::terrain_mesh_algorithm { return m_algorithm; }

    auto update(renderer&                                             engine,
                render_scene&                                         scene,
                thread_pool&                                          workers,
                const terrain_system::world&                          world,
                const terrain_system::world_partition::interest_view& interest) -> void;

private:
    friend auto terrain_render::run_streaming_self_check(uint64_t seed) -> void;
    auto        material_for(renderer& engine, int lod) -> handle_primary_pbr_material;

    struct tracked_chunk {
        handle_rendered_object_primary render_handle{};
        handle_mesh_asset              active_mesh_handle{};
        handle_mesh_asset              staged_mesh_handle{};
        uint64_t                       active_signature{};
        uint64_t                       staged_signature{};
        bool                           active{};
        bool                           has_render_object{};
        bool                           has_active_mesh{};
        bool                           staged_ready{};
        bool                           staged_empty{};
        bool                           has_staged_mesh{};
    };

    struct pending_result {
        terrain_system::chunk_id id;
        uint64_t                 signature;
        bool                     is_empty;
        async_upload_ticket      ticket;
    };

    struct cached_mesh_build_plan {
        terrain_render::detail::mesh_build_plan plan;
        terrain_render::terrain_mesh_algorithm  algorithm;
        uint64_t                                self_version{};
        terrain_system::chunk                   source;
    };

    struct replacement_group {
        terrain_system::chunk_id              region;
        std::vector<terrain_system::chunk_id> targets;
        std::vector<terrain_system::chunk_id> removals;
    };
    struct preparation_input {
        const void*                                                     interest_key{};
        std::vector<std::pair<terrain_system::chunk_id, double>>        final_cover;
        std::vector<std::pair<terrain_system::chunk_id, tracked_chunk>> tracked;
        std::vector<terrain_system::chunk_id>                           in_flight;
        uint64_t                                                        active_revision{};
        uint64_t                                                        selection_revision{};
        terrain_render::terrain_mesh_algorithm                          algorithm{};
    };
    struct prepared_target {
        terrain_system::chunk_id                id;
        double                                  distance{};
        terrain_render::detail::mesh_build_plan plan;
        std::optional<terrain_system::chunk>    source;
    };
    struct prepared_component {
        std::vector<size_t>                   targets;
        std::vector<terrain_system::chunk_id> removals;
        bool                                  queued{};
        bool                                  committed{};
    };
    struct prepared_cover {
        const void*                                                                            interest_key{};
        std::vector<prepared_target>                                                           targets;
        std::unordered_map<terrain_system::chunk_id, size_t, terrain_system::chunk_id::hasher> target_indices;
        std::vector<prepared_component>                                                        components;
        std::vector<size_t>                                                                    component_for_target;
        std::vector<size_t>                                                                    jobs;
        std::vector<terrain_system::chunk_id>                                                  retire;
        size_t                                                                                 next_job{};
        size_t                                                                                 next_retire{};
        uint64_t                                                                               active_revision{};
        uint64_t                                                                               selection_revision{};
        terrain_render::terrain_mesh_algorithm                                                 algorithm{};
    };
    auto prepare_streaming(preparation_input input, const terrain_system::world& world) -> std::unique_ptr<prepared_cover>;
    auto target_is_current(const prepared_target& target, const terrain_system::world& world) const -> bool;
    auto wake_component(size_t target) -> void;
    auto update_streaming(renderer& engine, render_scene& scene, thread_pool& workers, const terrain_system::world& world, const terrain_system::chunk_distance_map& final_cover, const void* interest_key, uint64_t interest_revision, uint64_t selection_revision) -> void;

    std::optional<handle_primary_pbr_material>                                                    m_default_material;
    std::array<std::optional<handle_primary_pbr_material>, 16>                                    m_lod_materials;
    bool                                                                                          m_color_by_lod{};
    bool                                                                                          m_materials_dirty{};
    terrain_render::terrain_mesh_algorithm                                                        m_algorithm{terrain_render::terrain_mesh_algorithm::cubic};
    std::unordered_map<terrain_system::chunk_id, tracked_chunk, terrain_system::chunk_id::hasher> m_tracked;
    std::unordered_set<terrain_system::chunk_id, terrain_system::chunk_id::hasher>                m_in_flight;
    terrain_system::chunk_id_set                                                                  m_mesh_plan_cover;
    std::unordered_map<terrain_system::chunk_id,
                       cached_mesh_build_plan,
                       terrain_system::chunk_id::hasher>
                                                                                                      m_mesh_plan_cache;
    std::mutex                                                                                        m_pending_mutex;
    std::vector<pending_result>                                                                       m_pending;
    // Below caches are owned by the single preparation job. It never touches live scene/GPU state.
    terrain_system::chunk_distance_map                                                                m_cached_final_cover;
    terrain_system::chunk_distance_map                                                                m_cached_final_ancestors;
    std::unordered_map<terrain_system::chunk_id, replacement_group, terrain_system::chunk_id::hasher> m_cached_groups;
    std::vector<terrain_system::chunk_id>                                                             m_cached_retire;
    uint64_t                                                                                          m_groups_active_revision{std::numeric_limits<uint64_t>::max()};
    std::unique_ptr<prepared_cover>                                                                   m_prepared_result;
    std::exception_ptr                                                                                m_preparation_error;
    // Main-thread scheduling state. Workers publish only under m_pending_mutex above.
    std::shared_ptr<prepared_cover>                                                                   m_prepared;
    std::deque<size_t>                                                                                m_dirty_components;
    work_limits                                                                                       m_limits;
    const void*                                                                                       m_seen_interest{};
    uint64_t                                                                                          m_seen_interest_revision{std::numeric_limits<uint64_t>::max()};
    uint64_t                                                                                          m_seen_data_revision{std::numeric_limits<uint64_t>::max()};
    uint64_t                                                                                          m_active_revision{};
    uint64_t                                                                                          m_preparation_count{};
    terrain_render::terrain_mesh_algorithm                                                            m_seen_algorithm{};
    bool                                                                                              m_preparing{};
    bool                                                                                              m_replan_requested{true};
    task_group                                                                                        m_jobs;
};
