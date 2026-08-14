#pragma once

#include "physics/physics_world.hpp" // full type needed: prepared_static_triangle_mesh_collision, handle_static_triangle_mesh_collision
#include "world/terrain_chunk.hpp"
#include "world/terrain_generation.hpp"
#include "world/terrain_mesher.hpp"
#include "world/terrain_types.hpp"

#include <cstdint>
#include <deque>
#include <filesystem>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

// Forward-declared rather than included in full — matches game_state.hpp's own
// forward-declaration discipline; terrain_world.cpp includes the real headers.
class renderer;
class render_scene;
class thread_pool;

// Owns all resident chunk state. Never stores a renderer*/physics_world* — both are passed as call
// parameters (matching this codebase's existing convention, e.g.
// game_object_registry::destroy(handle, render_scene&, physics_world&)), since a physics_world may
// not even exist for a given game_state (see game_state.hpp's request_physics()).
class terrain_world {
public:
    explicit terrain_world(terrain_layout_params                         layout     = {},
                           terrain_generation::terrain_generation_params generation = terrain_generation::terrain_generation_params::from_seed(0),
                           terrain_streaming_params                      streaming  = {});

    // Fixed-rate, renderer-free — headless-server-safe by construction. Drains completed Stage-A
    // (background generation) jobs, computes the sphere-filtered desired chunk set at every LOD
    // level around focus, submits new generation jobs for anything missing (up to
    // terrain_streaming_params::max_generation_jobs_per_tick), and marks resident chunks (below the
    // coarsest level) outside the desired set as no longer wz_desired. Never touches GPU/render_scene
    // state itself — pump_ready_chunks/pump_ready_colliders do the actual eviction teardown, since
    // only they have the access that requires.
    auto update_streaming(glm::dvec3 focus, thread_pool& pool) -> void;

    // Render-rate — needs render_scene, never callable headless. Drains completed Stage-B
    // (background mesh-build) jobs (uploading + registering/replacing each chunk's
    // rendered_object_primary), evicts any chunk update_streaming marked !wz_desired (destroying
    // its render object/mesh), and submits new mesh-build jobs for any chunk whose mesh is stale
    // relative to its cells (up to the same per-call job budget).
    auto pump_ready_chunks(glm::dvec3 focus, renderer& engine, render_scene& scene, thread_pool& pool, const terrain_material_bindings& bindings)
        -> void;

    // Gameplay-tick-rate only — physics_world access never belongs in render-rate code (see
    // game_state::request_physics). Installs/replaces colliders prepared off-thread by the same
    // job pump_ready_chunks submits for meshing (leaf-level only; every coarser level's job never
    // builds one), and destroys the collider half of any leaf chunk pump_ready_chunks has started
    // evicting — see try_finalize_chunk_eviction for why eviction is safely order-independent
    // between this and pump_ready_chunks.
    auto pump_ready_colliders(physics_world& physics) -> void;

    // The one edit entry point — set_cell always forces leaf resolution (a single point can't be
    // expressed at any coarser level); set_cells_sphere/set_cells_box are for brushes/explosions.
    // Every edit commits to the owning coarsest-level chunk's durable edit_log (creating that
    // chunk, still cells_pending, if it doesn't exist yet purely to hold the log) and is reapplied
    // directly to any currently-resident chunk (any level) it overlaps.
    auto set_cell(glm::dvec3 world_position, terrain_material material) -> void;
    auto set_cells_sphere(glm::dvec3 center, double radius, terrain_material material) -> void;
    auto set_cells_box(glm::dvec3 center, glm::dvec3 half_extent, terrain_material material) -> void;

    // Queries the gameplay-canonical leaf grid, never a coarser visual LOD. An empty result means
    // the owning leaf chunk has not finished generating yet; callers must not infer occupancy from
    // whichever coarse render chunk happened to win an asynchronous race in the meantime.
    auto wz_solid_at(glm::dvec3 world_position) const noexcept -> std::optional<bool>;

    // Both are called once, right after construction, from create_new_game/load_game — never
    // mid-session. bind_save_directory alone enables on-demand loading of the coarsest level's
    // persisted edit log (see find_or_create_chunk) and best-effort appends (see record_edit); pass
    // an empty path (the default-constructed state) to run purely in-memory, e.g. a headless
    // preview. reseed replaces the generation parameters/layout and discards every resident chunk —
    // nothing held from a previous seed is meaningful under a new one.
    auto bind_save_directory(std::filesystem::path terrain_dir) noexcept -> void;
    auto reseed(std::uint64_t seed, terrain_layout_params layout) -> void;

    auto layout() const noexcept -> const terrain_layout_params& {
        return m_layout;
    }

    auto generation() const noexcept -> const terrain_generation::terrain_generation_params& {
        return m_generation;
    }

    auto mesher_kind() const noexcept -> terrain_mesher_kind {
        return m_streaming.mesher_kind;
    }

    auto albedo_debug_mode() const noexcept -> terrain_albedo_debug_mode {
        return m_streaming.albedo_debug_mode;
    }

    // Both a no-op (aside from the redundant force_remesh_all skip) when set to the value already
    // in effect; otherwise every resident chunk is bumped so pump_ready_chunks's own
    // stale-mesh-generation check (mesh_generation != cell_generation) picks it back up and
    // resubmits it under the new setting — see submit_mesh_job's dispatch on m_streaming for where
    // that setting actually gets read.
    auto set_mesher_kind(terrain_mesher_kind kind) -> void;
    auto set_albedo_debug_mode(terrain_albedo_debug_mode mode) -> void;

private:
    struct stage_a_result {
        handle_terrain_chunk handle;
        terrain_chunk_coord  coord;
        terrain_chunk_grid   grid;
        terrain_depth_field  depth_field; // empty at the leaf level — see terrain_chunk::depth_field
    };
    struct stage_b_result {
        handle_terrain_chunk                    handle;
        terrain_chunk_coord                     coord;
        terrain_mesh_build_result               mesh;
        prepared_static_triangle_mesh_collision collider; // leaf-level only; empty (operator bool false) otherwise
        std::uint64_t                           source_cell_generation;
    };
    struct pending_collider_install {
        handle_terrain_chunk                    handle;
        prepared_static_triangle_mesh_collision collider;
        std::uint64_t                           source_cell_generation;
    };

    auto record_edit(terrain_edit_record record) -> void;
    auto find_or_create_chunk(terrain_chunk_coord coord) -> terrain_chunk&;
    auto find_chunk(terrain_chunk_coord coord) const noexcept -> const terrain_chunk*;
    auto update_durable_override(terrain_chunk& durable_chunk, const terrain_edit_record& record) -> void;
    auto wz_chunk_bounds_overlap(terrain_chunk_coord coord, glm::dvec3 bounds_min, glm::dvec3 bounds_max) const noexcept -> bool;
    auto compute_desired_set(glm::i64vec3 focus_chunk_coord, std::int32_t radius_chunks) const -> std::vector<glm::i64vec3>;
    auto submit_generation_job(terrain_chunk_coord coord, thread_pool& pool) -> void;
    auto submit_mesh_job(terrain_chunk& chunk, thread_pool& pool, const terrain_material_bindings& bindings) -> void;
    // See set_mesher_kind/set_albedo_debug_mode's own comment — the only two callers.
    auto force_remesh_all() -> void;
    auto build_effective_grid(const terrain_chunk& chunk) const -> terrain_chunk_grid;
    auto build_halo(terrain_chunk_coord coord) const -> terrain_chunk_halo;
    auto wz_same_level_halo_ready(terrain_chunk_coord coord) const noexcept -> bool;
    auto invalidate_chunk_mesh_and_dependents(terrain_chunk& chunk) -> void;
    auto bump_same_level_neighbor_generation(terrain_chunk_coord coord) -> void;
    auto collect_resident_child_chunks(glm::i64vec3 parent_chunk_coord, terrain_lod parent_level) const -> std::vector<glm::i64vec3>;
    auto bump_covering_parent_generation(glm::i64vec3 child_chunk_coord, terrain_lod child_level) -> void;
    auto set_coverage_committed(terrain_chunk& chunk, bool wz_committed) -> void;
    auto wz_coarser_coverage_current(const terrain_chunk& chunk) const noexcept -> bool;
    auto ancestor_chunk_coord(glm::i64vec3 chunk_coord, terrain_lod from_level, terrain_lod to_level) const noexcept -> glm::i64vec3;
    auto destroy_chunk_render_state(terrain_chunk& chunk, renderer& engine, render_scene& scene) -> void;
    // A chunk marked !wz_desired is only actually removed once BOTH its render half
    // (pump_ready_chunks) and collider half (pump_ready_colliders, leaf-level only) are torn down —
    // whichever of the two runs second for a given chunk is the one that performs the removal, so
    // eviction is correct regardless of which order those two, different-rate functions happen to
    // run in across a frame boundary. A chunk with neither half ever populated (e.g. it generated
    // entirely air, or isn't leaf-level so never had a collider) satisfies both conditions
    // immediately.
    auto try_finalize_chunk_eviction(handle_terrain_chunk handle) -> void;

    terrain_layout_params                                                                   m_layout;
    terrain_generation::terrain_generation_params                                           m_generation;
    terrain_streaming_params                                                                m_streaming;
    object_pool<terrain_chunk, handle_terrain_chunk>                                        m_chunks;
    std::unordered_map<terrain_chunk_coord, handle_terrain_chunk, terrain_chunk_coord_hash> m_index;
    std::uint64_t                                                                           m_next_edit_sequence{1};

    std::mutex                 m_completion_mutex;
    std::deque<stage_a_result> m_stage_a_completions;
    std::deque<stage_b_result> m_stage_b_completions;

    // Collider install/destroy is deferred from pump_ready_chunks (which drains stage_b_result,
    // render-rate) to pump_ready_colliders (gameplay-tick-rate, the only place physics_world is
    // accessible). Both run on the main thread, so the handoff needs no mutex; its source generation
    // is nevertheless revalidated at install time because an edit can occur between those two
    // main-thread phases and make the prepared collider obsolete.
    std::vector<pending_collider_install> m_pending_collider_installs;

    // Empty means "run purely in-memory" — see bind_save_directory's own comment.
    std::filesystem::path m_save_dir;
};
