#pragma once

#include "core/handle_pool.hpp"
#include "core/thread_pool.hpp"
#include "gameplay/game_state.hpp"
#include "graphics/render_common.hpp"
#include "graphics/terrain_mesh.hpp"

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

// Render-only realization of world_partition's best-ready octree cover. Chunk snapshots are cheap
// immutable values, so background meshing never reads live gameplay storage. Meshes stage outside
// the scene, and small octree subtrees switch covers atomically after every replacement is ready.
// Version and dependency checks discard stale results without taking a long-lived world lock.
//
// Two independent mesh algorithms coexist (see terrain_mesh_algorithm): the cubic mesher needs no
// neighbor data at all, so its chunks can commit the instant their own mesh is ready. The smooth
// mesher borrows boundary data from coarser touching neighbors, so a chunk built that way may only
// go visible beside the exact borrowed revision. That revision is either already active or commits
// atomically with its fine dependents; otherwise the mismatch reads as a crack or overlap.
class terrain_render_manager {
public:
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

    auto update(renderer&                              engine,
                render_scene&                          scene,
                thread_pool&                           workers,
                const terrain_system::world&           world,
                const terrain_system::world_partition& interest) -> void;

private:
    auto material_for(renderer& engine, int lod) -> handle_primary_pbr_material;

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
    };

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
    std::mutex                  m_pending_mutex;
    std::vector<pending_result> m_pending;
};
