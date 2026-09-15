#pragma once

#include "core/handle_pool.hpp"
#include "core/thread_pool.hpp"
#include "gameplay/game_state.hpp"
#include "graphics/render_common.hpp"

#include <mutex>
#include <unordered_set>

class renderer;
class render_scene;

// Render-only realization of world_partition's best-ready octree cover. Chunk snapshots are cheap
// immutable values, so background meshing never reads live gameplay storage. Meshes stage outside
// the scene, and small octree subtrees switch covers atomically after every replacement is ready.
// Version and transition checks discard stale results without taking a long-lived world lock.
class terrain_render_manager {
public:
    // Debug visualization: F4 calls this to switch every terrain object between its normal
    // material and a two-cycle LOD rainbow. Returns the new state for logging/UI.
    auto toggle_lod_coloring() noexcept -> bool {
        m_materials_dirty     = true;
        return m_color_by_lod = !m_color_by_lod;
    }
    [[nodiscard]] auto lod_coloring_enabled() const noexcept -> bool { return m_color_by_lod; }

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
        uint64_t                       active_version{};
        uint64_t                       active_transition_signature{};
        uint64_t                       staged_version{};
        uint64_t                       staged_transition_signature{};
        bool                           active{};
        bool                           has_render_object{};
        bool                           has_active_mesh{};
        bool                           staged_ready{};
        bool                           staged_empty{};
        bool                           has_staged_mesh{};
    };

    struct pending_result {
        terrain_system::chunk_id id;
        uint64_t                 snapshot_version;
        uint64_t                 transition_signature{};
        bool                     is_empty;
        async_upload_ticket      ticket;
    };

    std::optional<handle_primary_pbr_material>                                                    m_default_material;
    std::array<std::optional<handle_primary_pbr_material>, 16>                                    m_lod_materials;
    bool                                                                                          m_color_by_lod{};
    bool                                                                                          m_materials_dirty{true};
    // Once a full scan finds every desired mesh active or in flight, unchanged frames only need
    // to poll pending uploads; cover/edit revisions reopen the scan.
    bool                                                                                          m_submission_scan_complete{};
    uint64_t                                                                                      m_last_render_revision{};
    uint64_t                                                                                      m_last_edit_revision{};
    std::unordered_map<terrain_system::chunk_id, tracked_chunk, terrain_system::chunk_id::hasher> m_tracked;
    std::unordered_set<terrain_system::chunk_id, terrain_system::chunk_id::hasher>                m_in_flight;
    std::mutex                                                                                    m_pending_mutex;
    std::vector<pending_result>                                                                   m_pending;
};
