#include "world/terrain_world.hpp"
#include "core/thread_pool.hpp"
#include "graphics/renderer.hpp"
#include "perf/zone_marker.hpp"
#include "world/terrain_coord.hpp"
#include "world/terrain_persistence.hpp"
#include "world/terrain_topology.hpp"

#include "utils/integer_arithmetic.hpp"

namespace {

// Every distinct parent-level depth field a child chunk's trilinear parent-sample could actually
// read from: the covering parent (offset {0,0,0}) always, plus whichever face/edge/corner
// neighbor(s) the child's own position within its parent requires — see
// compute_needed_parent_offsets for exactly which. Never more than 8 entries (a corner-adjacent
// child needs all of them); most children need only 1 (interior) or 2 (face-adjacent).
struct terrain_parent_halo {
    std::vector<std::pair<glm::i64vec3, terrain_depth_field>> by_offset;
};

auto find_halo_field(const terrain_parent_halo& halo, glm::i64vec3 offset) noexcept -> const terrain_depth_field* {
    for (const auto& [candidate_offset, field] : halo.by_offset) {
        if (candidate_offset == offset)
            return &field;
    }
    return nullptr;
}

// The set of parent-chunk offsets (relative to the covering parent, each axis in {-1,0,1}) whose
// depth field a child chunk's trilinear parent-sample could actually read from, determined by
// whether the child sits at the first or last position within its parent along each axis — a
// child anywhere in the interior along a given axis can never need a neighbor on that axis, since
// the trilinear stencil reaches at most half a parent cell beyond a query position and
// cells_per_chunk_axis (32) is comfortably larger than level_ratio (4). Always includes {0,0,0}
// (the covering parent itself); a child at a corner of its parent needs all 8 combinations (the
// covering parent plus the 7 face/edge/corner neighbors in that corner's octant).
auto compute_needed_parent_offsets(glm::i64vec3 child_chunk_coord, glm::i64vec3 parent_chunk_coord, std::int32_t level_ratio)
    -> std::vector<glm::i64vec3> {
    const glm::i64vec3 local_index = child_chunk_coord - parent_chunk_coord * static_cast<std::int64_t>(level_ratio);
    const auto         axis_offset = [level_ratio](std::int64_t index) noexcept -> std::int64_t {
        if (index == 0)
            return -1;
        if (index == level_ratio - 1)
            return 1;
        return 0;
    };
    const glm::i64vec3 extreme{axis_offset(local_index.x), axis_offset(local_index.y), axis_offset(local_index.z)};

    std::vector<glm::i64vec3> offsets;
    for (std::int64_t dx : {std::int64_t{0}, extreme.x}) {
        for (std::int64_t dy : {std::int64_t{0}, extreme.y}) {
            for (std::int64_t dz : {std::int64_t{0}, extreme.z}) {
                const glm::i64vec3 offset{dx, dy, dz};
                if (std::find(offsets.begin(), offsets.end(), offset) == offsets.end())
                    offsets.push_back(offset);
            }
        }
    }
    return offsets;
}

// Trilinear sample of a parent-level depth field at an arbitrary child-level world position — the
// "take advantage of the approximation" half of the generation cascade (see
// terrain_world::submit_generation_job). Reaches into whichever neighboring parent chunk(s) the
// halo actually carries instead of clamping at the covering parent's own cell-index bounds: a
// child chunk touching a parent boundary used to clamp to a flat, repeated edge value there, and
// two sibling children on either side of that same parent boundary would independently clamp to
// *different* parents' own edge values — a real value-level discontinuity, not just a gradient
// kink, showing up as a visible flat cut across cylinders/hubs that happen to cross a parent chunk
// boundary. Sampling the real neighbor instead makes this mathematically continuous across that
// boundary, matching how two neighboring root chunks now agree on which edges exist in the first
// place (see resolve_topology_context's own comment) — this is the next link in the same chain.
auto sample_parent_depth_field_trilinear(const terrain_parent_halo& halo, const terrain_layout_params& layout, glm::i64vec3 parent_chunk_coord, terrain_lod parent_level, glm::dvec3 world_position) noexcept
    -> terrain_topology::topology_depth {
    const std::int32_t n                   = layout.cells_per_chunk_axis;
    const double       parent_cell_size    = layout.cell_size(parent_level);
    const glm::dvec3   parent_chunk_origin = terrain_coord::chunk_world_origin(parent_chunk_coord, parent_cell_size, n);

    // Continuous parent-local cell-index coordinate — cell centers sit at integer + 0.5.
    const glm::dvec3 local = (world_position - parent_chunk_origin) / parent_cell_size - glm::dvec3{0.5};

    const auto         floor_index = [](double v) noexcept -> std::int32_t { return static_cast<std::int32_t>(std::floor(v)); };
    const std::int32_t x0 = floor_index(local.x), y0 = floor_index(local.y), z0 = floor_index(local.z);
    const std::int32_t x1 = x0 + 1, y1 = y0 + 1, z1 = z0 + 1;
    const double       tx = std::clamp(local.x - static_cast<double>(x0), 0.0, 1.0);
    const double       ty = std::clamp(local.y - static_cast<double>(y0), 0.0, 1.0);
    const double       tz = std::clamp(local.z - static_cast<double>(z0), 0.0, 1.0);

    // Resolves a possibly-out-of-[0,n-1] parent-cell index to (which neighbor offset owns it, the
    // local index within that neighbor's own grid) — never more than one chunk-width out, per
    // compute_needed_parent_offsets's own comment.
    const auto resolve_axis = [n](std::int32_t index) noexcept -> std::pair<std::int64_t, std::int32_t> {
        if (index < 0)
            return {-1, index + n};
        if (index >= n)
            return {1, index - n};
        return {0, index};
    };

    const auto at = [&](std::int32_t x, std::int32_t y, std::int32_t z) noexcept -> terrain_topology::topology_depth_field_entry {
        const auto [ox, lx]              = resolve_axis(x);
        const auto [oy, ly]              = resolve_axis(y);
        const auto [oz, lz]              = resolve_axis(z);
        const terrain_depth_field* field = find_halo_field(halo, glm::i64vec3{ox, oy, oz});
        // Shouldn't happen: submit_if_needed gates every offset compute_needed_parent_offsets
        // returns on that neighbor being resident and cells_ready before this job is ever
        // submitted. Falling back to a default (air-ish, deeply negative) entry rather than
        // crashing keeps this noexcept if that invariant is ever violated.
        if (field == nullptr || field->cells.empty())
            return {};
        return field->cells[terrain_chunk_grid::flat_index(lx, ly, lz, n)];
    };
    // hub_center: pick whichever endpoint's own depth is larger rather than interpolating the
    // *point* (blending two different junctions' positions is meaningless) — matches "biggest
    // depth wins" everywhere else in this system. Interpolation stays in float (matching the
    // compact entry's own precision); only the final result is promoted to double for
    // refine_topology_depth, which is the one place that still needs it.
    const auto lerp_entry = [](const terrain_topology::topology_depth_field_entry& a, const terrain_topology::topology_depth_field_entry& b, float t) noexcept {
        terrain_topology::topology_depth_field_entry result;
        result.hub_depth      = glm::mix(a.hub_depth, b.hub_depth, t);
        result.cylinder_depth = glm::mix(a.cylinder_depth, b.cylinder_depth, t);
        result.hub_center     = a.hub_depth >= b.hub_depth ? a.hub_center : b.hub_center;
        return result;
    };

    const float                                        ftx = static_cast<float>(tx), fty = static_cast<float>(ty), ftz = static_cast<float>(tz);
    const terrain_topology::topology_depth_field_entry c00 = lerp_entry(at(x0, y0, z0), at(x1, y0, z0), ftx);
    const terrain_topology::topology_depth_field_entry c10 = lerp_entry(at(x0, y1, z0), at(x1, y1, z0), ftx);
    const terrain_topology::topology_depth_field_entry c01 = lerp_entry(at(x0, y0, z1), at(x1, y0, z1), ftx);
    const terrain_topology::topology_depth_field_entry c11 = lerp_entry(at(x0, y1, z1), at(x1, y1, z1), ftx);
    const terrain_topology::topology_depth_field_entry c0  = lerp_entry(c00, c10, fty);
    const terrain_topology::topology_depth_field_entry c1  = lerp_entry(c01, c11, fty);
    const terrain_topology::topology_depth_field_entry c   = lerp_entry(c0, c1, ftz);

    // cylinder_axis_point is left default: refine_topology_depth never reads it (cylinder
    // refinement noise samples world_position directly), and it's not stored in the compact field
    // entry — see topology_depth_field_entry's own comment.
    terrain_topology::topology_depth result;
    result.hub_depth      = static_cast<double>(c.hub_depth);
    result.cylinder_depth = static_cast<double>(c.cylinder_depth);
    result.hub_center     = glm::dvec3{c.hub_center};
    return result;
}

} // namespace

terrain_world::terrain_world(terrain_layout_params                         layout,
                             terrain_generation::terrain_generation_params generation,
                             terrain_streaming_params                      streaming)
    : m_layout(layout)
    , m_generation(std::move(generation))
    , m_streaming(streaming) {}

auto terrain_world::find_chunk(terrain_chunk_coord coord) const noexcept -> const terrain_chunk* {
    const auto found = m_index.find(coord);
    if (found == m_index.end())
        return nullptr;
    return m_chunks.get(found->second);
}

auto terrain_world::find_or_create_chunk(terrain_chunk_coord coord) -> terrain_chunk& {
    const auto found = m_index.find(coord);
    if (found != m_index.end())
        return *m_chunks.get(found->second);

    terrain_chunk chunk;
    chunk.coord = coord;
    // The coarsest level is the durable edit-log owner (see record_edit) — the first time this
    // session sees one of its chunks, load whatever was persisted for it before, so streaming into
    // a previously-edited region picks up those edits even though this specific terrain_chunk
    // object was never resident before now. Best-effort (never throws): an empty result covers
    // both "never edited" and "corrupt file", identically safe to proceed with.
    if (coord.lod == m_layout.coarsest_level() && !m_save_dir.empty())
        chunk.edit_log = terrain_persistence::load_terrain_edit_log(m_save_dir, coord.coord);

    const handle_terrain_chunk handle = m_chunks.create(std::move(chunk));
    m_index.emplace(coord, handle);
    return *m_chunks.get(handle);
}

auto terrain_world::bind_save_directory(std::filesystem::path terrain_dir) noexcept -> void {
    m_save_dir = std::move(terrain_dir);
}

auto terrain_world::reseed(std::uint64_t seed, terrain_layout_params layout) -> void {
    m_layout     = layout;
    m_generation = terrain_generation::terrain_generation_params::from_seed(seed);
    // Nothing resident is meaningful under a different seed/layout — chunk coordinates, cell
    // sizes, and the procedural content they'd regenerate to all potentially change at once.
    m_chunks.clear();
    m_index.clear();
    m_stage_a_completions.clear();
    m_stage_b_completions.clear();
    m_pending_collider_installs.clear();
    m_next_edit_sequence = 1;
}

// ---------------------------------------------------------------------------------------------
// Editing (unchanged from phase 2)
// ---------------------------------------------------------------------------------------------

auto terrain_world::set_cell(glm::dvec3 world_position, terrain_material material) -> void {
    const double half = m_layout.leaf_cell_size * 0.5;
    record_edit({
        .shape        = terrain_edit_shape::single_cell,
        .world_center = world_position,
        .half_extent  = glm::dvec3{half},
        .material     = material,
    });
}

auto terrain_world::set_cells_sphere(glm::dvec3 center, double radius, terrain_material material) -> void {
    record_edit({
        .shape        = terrain_edit_shape::sphere,
        .world_center = center,
        .half_extent  = glm::dvec3{radius},
        .material     = material,
    });
}

auto terrain_world::set_cells_box(glm::dvec3 center, glm::dvec3 half_extent, terrain_material material) -> void {
    record_edit({
        .shape        = terrain_edit_shape::box,
        .world_center = center,
        .half_extent  = half_extent,
        .material     = material,
    });
}

auto terrain_world::wz_solid_at(glm::dvec3 world_position) const noexcept -> std::optional<bool> {
    const std::int32_t   n          = m_layout.cells_per_chunk_axis;
    const glm::i64vec3   cell_index = terrain_coord::world_to_cell_index(world_position, m_layout.leaf_cell_size);
    const terrain_chunk* chunk      = find_chunk({
        .coord = terrain_coord::chunk_coord_of_cell_index(cell_index, n),
        .lod   = m_layout.finest_level(),
    });
    if (!chunk || chunk->stage == terrain_chunk_stage::cells_pending || chunk->stage == terrain_chunk_stage::cells_generating)
        return std::nullopt;

    const glm::ivec3  local = terrain_coord::local_cell_of_cell_index(cell_index, n);
    const std::size_t index = terrain_chunk_grid::flat_index(local.x, local.y, local.z, n);
    if (index >= chunk->grid.cells.size())
        return std::nullopt;
    return chunk->grid.cells[index] != terrain_material::air;
}

auto terrain_world::update_durable_override(terrain_chunk& durable_chunk, const terrain_edit_record& record) -> void {
    const std::int32_t n                 = m_layout.cells_per_chunk_axis;
    const double       durable_cell_size = m_layout.cell_size(m_layout.coarsest_level());
    const glm::dvec3   chunk_origin      = terrain_coord::chunk_world_origin(durable_chunk.coord.coord, durable_cell_size, n);

    for (std::int32_t z = 0; z < n; ++z) {
        for (std::int32_t y = 0; y < n; ++y) {
            for (std::int32_t x = 0; x < n; ++x) {
                const glm::dvec3 cell_center = chunk_origin + glm::dvec3{
                                                                  (static_cast<double>(x) + 0.5) * durable_cell_size,
                                                                  (static_cast<double>(y) + 0.5) * durable_cell_size,
                                                                  (static_cast<double>(z) + 0.5) * durable_cell_size,
                                                              };
                if (wz_edit_record_contains(record, cell_center)) {
                    const auto flat_index                      = static_cast<std::int64_t>(terrain_chunk_grid::flat_index(x, y, z, n));
                    durable_chunk.durable_override[flat_index] = record.material;
                }
            }
        }
    }
}

auto terrain_world::wz_chunk_bounds_overlap(terrain_chunk_coord coord, glm::dvec3 bounds_min, glm::dvec3 bounds_max) const noexcept -> bool {
    const double     cell_size = m_layout.cell_size(coord.lod);
    const glm::dvec3 chunk_min = terrain_coord::chunk_world_origin(coord.coord, cell_size, m_layout.cells_per_chunk_axis);
    const glm::dvec3 chunk_max = chunk_min + glm::dvec3{cell_size * static_cast<double>(m_layout.cells_per_chunk_axis)};
    return chunk_min.x <= bounds_max.x && chunk_max.x >= bounds_min.x && chunk_min.y <= bounds_max.y && chunk_max.y >= bounds_min.y &&
           chunk_min.z <= bounds_max.z && chunk_max.z >= bounds_min.z;
}

auto terrain_world::record_edit(terrain_edit_record record) -> void {
    record.sequence = m_next_edit_sequence++;

    const auto [bounds_min, bounds_max]  = edit_record_world_bounds(record);
    const terrain_lod  durable_level     = m_layout.coarsest_level();
    const double       durable_cell_size = m_layout.cell_size(durable_level);
    const glm::i64vec3 durable_chunk_min = terrain_coord::chunk_coord_of_cell_index(
        terrain_coord::world_to_cell_index(bounds_min, durable_cell_size),
        m_layout.cells_per_chunk_axis);
    const glm::i64vec3 durable_chunk_max = terrain_coord::chunk_coord_of_cell_index(
        terrain_coord::world_to_cell_index(bounds_max, durable_cell_size),
        m_layout.cells_per_chunk_axis);

    // Append to every coarsest-level chunk's durable log whose footprint overlaps the edit — almost
    // always exactly one, more only for an edit that straddles a coarsest-level chunk boundary.
    // Auto-creates a still-cells_pending chunk purely to hold the log if it doesn't exist yet
    // (persistence and streaming both replay this log the moment that chunk generates).
    for (std::int64_t cz = durable_chunk_min.z; cz <= durable_chunk_max.z; ++cz) {
        for (std::int64_t cy = durable_chunk_min.y; cy <= durable_chunk_max.y; ++cy) {
            for (std::int64_t cx = durable_chunk_min.x; cx <= durable_chunk_max.x; ++cx) {
                terrain_chunk& durable_chunk = find_or_create_chunk({
                    .coord = {cx, cy, cz},
                    .lod   = durable_level
                });
                durable_chunk.edit_log.push_back(record);
                update_durable_override(durable_chunk, record);
                if (!m_save_dir.empty())
                    terrain_persistence::append_terrain_edit_record(m_save_dir, durable_chunk.coord.coord, record);
            }
        }
    }

    // Reapply directly to any currently-resident chunk (any level, including the coarsest-level
    // chunks just touched above) whose own bounds overlap — this is what makes the edit visible
    // immediately without waiting for a regeneration pass.
    std::vector<terrain_chunk*> changed_chunks;
    for (terrain_chunk& chunk : m_chunks.items()) {
        if (chunk.stage == terrain_chunk_stage::cells_pending || chunk.stage == terrain_chunk_stage::cells_generating)
            continue;
        if (!wz_chunk_bounds_overlap(chunk.coord, bounds_min, bounds_max))
            continue;
        const std::array<terrain_edit_record, 1> single_record{record};
        apply_edit_log(single_record, chunk.grid, m_layout, chunk.coord);
        changed_chunks.push_back(&chunk);
    }
    // A same-level mesh owns a snapshot of each face neighbor's boundary cells. Invalidating only
    // the edited chunk leaves those dependent snapshots permanently stale when an edit reaches a
    // chunk boundary, so notify the six dependents after every affected grid has been patched.
    for (terrain_chunk* chunk : changed_chunks)
        invalidate_chunk_mesh_and_dependents(*chunk);
}

// ---------------------------------------------------------------------------------------------
// Streaming
// ---------------------------------------------------------------------------------------------

auto terrain_world::compute_desired_set(glm::i64vec3 focus_chunk_coord, std::int32_t radius_chunks) const -> std::vector<glm::i64vec3> {
    std::vector<std::pair<std::uint64_t, glm::i64vec3>> candidates;
    const std::uint64_t                                 radius_sq = static_cast<std::uint64_t>(radius_chunks) * static_cast<std::uint64_t>(radius_chunks);
    for (std::int64_t dz = -radius_chunks; dz <= radius_chunks; ++dz) {
        for (std::int64_t dy = -radius_chunks; dy <= radius_chunks; ++dy) {
            for (std::int64_t dx = -radius_chunks; dx <= radius_chunks; ++dx) {
                const std::uint64_t distance_sq = integer_arithmetic::squared_length_saturated(dx, dy, dz);
                if (distance_sq <= radius_sq)
                    candidates.emplace_back(distance_sq, focus_chunk_coord + glm::i64vec3{dx, dy, dz});
            }
        }
    }

    // Nearest-first: submit_if_needed's/pump_ready_chunks's per-tick job budget must spend its
    // limited slots on the closest still-pending chunks. Without this, a raster scan order (fixed
    // dz-then-dy-then-dx) can leave the chunks right around the focus point queued behind thousands
    // of far-corner-of-the-sphere ones purely by iteration order — invisible at a small radius (a
    // few hundred chunks resolve in well under a second regardless of order) but a real multi-ten-
    // second stall in time-to-first-visible-frame once a level's own radius covers many thousands.
    std::sort(candidates.begin(), candidates.end(), [](const auto& a, const auto& b) noexcept { return a.first < b.first; });

    std::vector<glm::i64vec3> result;
    result.reserve(candidates.size());
    for (const auto& [distance_sq, coord] : candidates)
        result.push_back(coord);
    return result;
}

auto terrain_world::ancestor_chunk_coord(glm::i64vec3 chunk_coord, terrain_lod from_level, terrain_lod to_level) const noexcept
    -> glm::i64vec3 {
    glm::i64vec3 result = chunk_coord;
    for (terrain_lod level = from_level; level < to_level; ++level)
        result = terrain_coord::parent_chunk_coord(result, m_layout.level_ratio);
    return result;
}

auto terrain_world::bump_covering_parent_generation(glm::i64vec3 child_chunk_coord, terrain_lod child_level) -> void {
    if (child_level >= m_layout.coarsest_level())
        return; // no coarser level exists
    const glm::i64vec3 parent_coord = terrain_coord::parent_chunk_coord(child_chunk_coord, m_layout.level_ratio);
    const auto         found        = m_index.find({.coord = parent_coord, .lod = child_level + 1});
    if (found == m_index.end())
        return;
    if (terrain_chunk* parent_chunk = m_chunks.get(found->second))
        // Child commitment changes the parent's effective (masked) grid. The shared invalidation
        // rule also reaches adjacent parents whose halos snapshot this boundary.
        invalidate_chunk_mesh_and_dependents(*parent_chunk);
}

auto terrain_world::set_coverage_committed(terrain_chunk& chunk, bool wz_committed) -> void {
    if (chunk.wz_coverage_committed == wz_committed)
        return;
    chunk.wz_coverage_committed = wz_committed;
    bump_covering_parent_generation(chunk.coord.coord, chunk.coord.lod);
}

auto terrain_world::wz_coarser_coverage_current(const terrain_chunk& chunk) const noexcept -> bool {
    glm::i64vec3 coord = chunk.coord.coord;
    for (terrain_lod level = chunk.coord.lod + 1; level <= m_layout.coarsest_level(); ++level) {
        coord                         = terrain_coord::parent_chunk_coord(coord, m_layout.level_ratio);
        const terrain_chunk* ancestor = find_chunk({.coord = coord, .lod = level});
        if (!ancestor)
            return false;
        if (!ancestor->wz_coverage_committed)
            continue; // this ancestor is handing off too; look for the first active one above it
        return ancestor->stage == terrain_chunk_stage::mesh_ready && ancestor->mesh_generation == ancestor->cell_generation;
    }
    return true; // no coarser level: retiring beyond the coarsest render set intentionally reveals nothing
}

auto terrain_world::submit_generation_job(terrain_chunk_coord coord, thread_pool& pool) -> void {
    terrain_chunk&             chunk  = find_or_create_chunk(coord);
    const handle_terrain_chunk handle = m_index.at(coord);
    chunk.stage                       = terrain_chunk_stage::cells_generating;

    // The relevant durable edits, captured by value now (main thread) — any level below the
    // coarsest consults its ancestor coarsest-level chunk's log (its own edit_log/durable_override
    // stay empty by design); the coarsest level consults its own. Either way this is a synchronous
    // read of already-committed state, so it needs no synchronization with a job that hasn't been
    // submitted yet.
    std::vector<terrain_edit_record> edit_log_copy;
    if (coord.lod == m_layout.coarsest_level()) {
        edit_log_copy = chunk.edit_log;
    } else {
        const glm::i64vec3 durable_coord = ancestor_chunk_coord(coord.coord, coord.lod, m_layout.coarsest_level());
        if (const terrain_chunk* durable_chunk = find_chunk({.coord = durable_coord, .lod = m_layout.coarsest_level()}))
            edit_log_copy = durable_chunk->edit_log;
    }

    // The covering parent chunk's depth field, plus whichever face/edge/corner neighbor parent(s)
    // this child's own position within its parent requires (see compute_needed_parent_offsets),
    // all copied by value now (main thread, synchronous read of already-committed state) — the
    // caller (update_streaming's submit_if_needed) only reaches this once every one of those
    // offsets' parent chunk is cells_ready, so none of them are empty for a non-coarsest level in
    // practice; the coarsest level needs no parent at all.
    const bool          wz_root = coord.lod == m_layout.coarsest_level();
    glm::i64vec3        parent_coord{};
    terrain_parent_halo parent_halo;
    if (!wz_root) {
        parent_coord = terrain_coord::parent_chunk_coord(coord.coord, m_layout.level_ratio);
        for (const glm::i64vec3& offset : compute_needed_parent_offsets(coord.coord, parent_coord, m_layout.level_ratio)) {
            if (const terrain_chunk* neighbor = find_chunk({.coord = parent_coord + offset, .lod = coord.lod + 1}))
                parent_halo.by_offset.push_back({offset, neighbor->depth_field});
        }
    }

    terrain_layout_params                         layout      = m_layout;
    terrain_generation::terrain_generation_params generation  = m_generation;
    std::mutex*                                   mutex       = &m_completion_mutex;
    std::deque<stage_a_result>*                   completions = &m_stage_a_completions;

    // Raw pointers into *this are safe here only because application::run() calls
    // background_thread_pool.shutdown() (which blocks until every in-flight job finishes) before
    // game_state — and therefore this terrain_world — is destroyed; see app.hpp's own comment on
    // background_thread_pool for exactly this hazard.
    pool.submit([layout, generation = std::move(generation), handle, coord, edit_log = std::move(edit_log_copy), wz_root, parent_coord, parent_halo = std::move(parent_halo), mutex, completions]() {
        perf_zone_cpu zone("terrain_generate_chunk");

        const std::int32_t n             = layout.cells_per_chunk_axis;
        const double       cell_size     = layout.cell_size(coord.lod);
        const glm::dvec3   chunk_origin  = terrain_coord::chunk_world_origin(coord.coord, cell_size, n);
        const bool         wz_leaf       = coord.lod == layout.finest_level();
        const int          pyramid_index = terrain_topology::pyramid_level_index_for_terrain_level(layout.level_count, coord.lod);

        // Only the coarsest (root) level ever needs a fresh junction-lattice/cylinder-edge query —
        // every other level derives its depth from its parent's already-resolved field plus exactly
        // one refine_topology_depth step, never re-touching a coarser noise term or re-searching
        // the lattice at all. Resolved once per chunk, not once per cell: every cell in a root
        // chunk shares the same nearby-junction/cylinder-edge set. Passing the chunk's own full
        // [min, max] footprint (not just its center) is what makes two neighboring root chunks
        // agree on a link between two junctions instead of independently discovering different
        // candidate sets — see resolve_topology_context's own comment for why.
        std::optional<terrain_topology::topology_context> root_context;
        if (wz_root) {
            perf_zone_cpu    resolve_zone("terrain_resolve_topology_context");
            const glm::dvec3 chunk_max = chunk_origin + glm::dvec3{static_cast<double>(n) * cell_size};
            root_context               = terrain_topology::resolve_topology_context(generation.topology, chunk_origin, chunk_max);
        }

        terrain_chunk_grid grid;
        grid.cells.assign(static_cast<std::size_t>(n) * static_cast<std::size_t>(n) * static_cast<std::size_t>(n), terrain_material::air);
        terrain_depth_field depth_field;
        if (!wz_leaf)
            depth_field.cells.assign(grid.cells.size(), terrain_topology::topology_depth_field_entry{});

        for (std::int32_t z = 0; z < n; ++z) {
            for (std::int32_t y = 0; y < n; ++y) {
                for (std::int32_t x = 0; x < n; ++x) {
                    const glm::dvec3                       cell_center = chunk_origin + glm::dvec3{
                                                                                            (static_cast<double>(x) + 0.5) * cell_size,
                                                                                            (static_cast<double>(y) + 0.5) * cell_size,
                                                                                            (static_cast<double>(z) + 0.5) * cell_size,
                                                                                        };
                    const terrain_topology::topology_depth parent_or_raw =
                        wz_root ? terrain_topology::sample_raw_topology_depth(*root_context, generation.topology, cell_center)
                                : sample_parent_depth_field_trilinear(parent_halo, layout, parent_coord, coord.lod + 1, cell_center);
                    const terrain_topology::topology_depth resolved =
                        terrain_topology::refine_topology_depth(generation.topology, pyramid_index, cell_center, parent_or_raw);
                    if (!wz_leaf) {
                        depth_field.cells[terrain_chunk_grid::flat_index(x, y, z, n)] = {
                            .hub_depth      = static_cast<float>(resolved.hub_depth),
                            .cylinder_depth = static_cast<float>(resolved.cylinder_depth),
                            .hub_center     = glm::vec3{resolved.hub_center},
                        };
                    }

                    const terrain_topology::topology_sample sample = terrain_topology::topology_sample_from_depth(resolved);
                    grid.at(x, y, z, n)                            = wz_leaf ? terrain_generation::classify_detail_material(generation, sample, cell_center)
                                                                             : terrain_generation::classify_macro_material(sample);
                }
            }
        }
        apply_edit_log(edit_log, grid, layout, coord);

        std::scoped_lock lock{*mutex};
        completions->push_back({.handle = handle, .coord = coord, .grid = std::move(grid), .depth_field = std::move(depth_field)});
    });
}

// Coverage is an explicit committed state rather than render_object presence. An empty child mesh
// is still an authoritative near-LOD answer, and a child whose own triangles are fully masked by
// finer descendants must continue suppressing its parent. cells_ready alone is still insufficient:
// padding-only chunks reach it without ever being meshed, so treating them as coverage would create
// holes. wz_coverage_committed becomes true only when a current mesh result is adopted.
auto terrain_world::collect_resident_child_chunks(glm::i64vec3 parent_chunk_coord, terrain_lod parent_level) const -> std::vector<glm::i64vec3> {
    std::vector<glm::i64vec3> result;
    if (parent_level <= m_layout.finest_level())
        return result; // the leaf has no finer children

    const terrain_lod  child_level = parent_level - 1;
    const std::int64_t r           = m_layout.level_ratio;
    result.reserve(static_cast<std::size_t>(r * r * r));
    // A parent chunk covers exactly r child chunks per axis. Enumerating that bounded coordinate
    // block (64 lookups for today's r=4) avoids scanning the entire multi-level resident pool for
    // every effective-grid and neighbor-halo snapshot.
    const glm::i64vec3 child_min = parent_chunk_coord * r;
    for (std::int64_t z = 0; z < r; ++z) {
        for (std::int64_t y = 0; y < r; ++y) {
            for (std::int64_t x = 0; x < r; ++x) {
                const glm::i64vec3 child_coord = child_min + glm::i64vec3{x, y, z};
                if (const terrain_chunk* child = find_chunk({.coord = child_coord, .lod = child_level});
                    child && child->wz_coverage_committed)
                    result.push_back(child_coord);
            }
        }
    }
    return result;
}

// Notifies every same-level face neighbor that coord's effective boundary changed. Each resident
// neighbor's cell_generation doubles as its mesh-input generation: bumping it rejects an in-flight
// result or schedules a committed mesh for replacement, so its next halo snapshots coord anew.
auto terrain_world::bump_same_level_neighbor_generation(terrain_chunk_coord coord) -> void {
    const auto bump_at = [&](glm::i64vec3 offset) {
        const auto found = m_index.find({.coord = coord.coord + offset, .lod = coord.lod});
        if (found == m_index.end())
            return;
        if (terrain_chunk* neighbor = m_chunks.get(found->second))
            ++neighbor->cell_generation;
    };
    for (int face_index = 0; face_index < 6; ++face_index)
        bump_at(terrain_face_neighbor_offset(face_index));
    // Diagonal (edge/corner) neighbors too — see terrain_chunk_halo's own comment on why the
    // marching-cubes/surface-nets mesher needs them. Without this, a chunk whose corner/edge
    // neighbor happened to become ready *after* it had already meshed would keep showing that
    // corner's old air-fallback approximation forever, instead of self-healing on the next real
    // change the way every other halo dependency here already does.
    for (int edge_index = 0; edge_index < 12; ++edge_index)
        bump_at(terrain_edge_neighbor_offset(edge_index));
    for (int corner_index = 0; corner_index < 8; ++corner_index)
        bump_at(terrain_corner_neighbor_offset(corner_index));
}

auto terrain_world::invalidate_chunk_mesh_and_dependents(terrain_chunk& chunk) -> void {
    ++chunk.cell_generation;
    bump_same_level_neighbor_generation(chunk.coord);
}

// Captures the six real same-level boundary layers used by one mesh job. Eligibility separately
// requires all six neighbors' cells to be ready; it never requires those padding-ring neighbors to
// have meshes of their own. Keeping readiness and mesh commitment distinct avoids both a cyclic
// mesh dependency and scheduling-dependent guesses at chunk boundaries.
auto terrain_world::build_halo(terrain_chunk_coord coord) const -> terrain_chunk_halo {
    terrain_chunk_halo halo;
    const std::int32_t n = m_layout.cells_per_chunk_axis;

    // Resolves a same-level neighbor's rendered ("effective") grid — masked for resident children
    // exactly like build_effective_grid, since a coarse neighbor's raw grid isn't necessarily what
    // it actually shows: committed children mask part of it away, and the two sides of an LOD seam
    // must agree about whether their shared boundary is solid. nullptr means the neighbor isn't
    // resident/ready (defensive; eligibility normally prevents this path from mattering). Keeps
    // masked copies alive in masked_storage (a deque so earlier pointers this function already
    // handed out stay valid — unlike a vector, push_back never reallocates/invalidates existing
    // elements) until build_halo returns.
    std::deque<terrain_chunk_grid> masked_storage;
    const auto                     resolve_effective_neighbor = [&](glm::i64vec3 neighbor_chunk_coord) noexcept -> const terrain_chunk_grid* {
        const terrain_chunk* neighbor = find_chunk({.coord = neighbor_chunk_coord, .lod = coord.lod});
        if (!neighbor || neighbor->stage == terrain_chunk_stage::cells_pending || neighbor->stage == terrain_chunk_stage::cells_generating)
            return nullptr;
        if (neighbor->coord.lod > m_layout.finest_level()) {
            const std::vector<glm::i64vec3> children = collect_resident_child_chunks(neighbor->coord.coord, neighbor->coord.lod);
            if (!children.empty()) {
                masked_storage.push_back(neighbor->grid);
                mask_parent_grid_for_resident_children(masked_storage.back(), m_layout, neighbor->coord.coord, children);
                return &masked_storage.back();
            }
        }
        return &neighbor->grid;
    };

    for (int face_index = 0; face_index < 6; ++face_index) {
        const glm::i64vec3        offset               = terrain_face_neighbor_offset(face_index);
        const terrain_chunk_grid* p_effective_neighbor = resolve_effective_neighbor(coord.coord + offset);
        if (!p_effective_neighbor)
            continue;

        const std::array<int, 2> axes           = terrain_face_varying_axes(face_index);
        const bool               positive_face  = (face_index % 2) == 0;
        const std::int32_t       boundary_index = positive_face ? 0 : n - 1;
        const int                normal_axis    = face_index / 2;

        std::vector<terrain_material> layer(static_cast<std::size_t>(n) * static_cast<std::size_t>(n));
        for (std::int32_t b = 0; b < n; ++b) {
            for (std::int32_t a = 0; a < n; ++a) {
                std::array<std::int32_t, 3> local{};
                local[static_cast<std::size_t>(axes[0])]     = a;
                local[static_cast<std::size_t>(axes[1])]     = b;
                local[static_cast<std::size_t>(normal_axis)] = boundary_index;
                layer[terrain_halo_local_index(a, b, n)]     = p_effective_neighbor->at(local[0], local[1], local[2], n);
            }
        }
        halo.faces[static_cast<std::size_t>(face_index)] = std::move(layer);
    }

    // Edges: same idea, but the shared boundary is a single n-length line (varying along whichever
    // one axis terrain_edge_varying_axis names for this edge) rather than a full n*n layer — see
    // terrain_chunk_halo's own comment for why only the marching-cubes/surface-nets mesher needs
    // this (the cube mesher's neighbor_material never looks at more than one face at a time).
    for (int edge_index = 0; edge_index < 12; ++edge_index) {
        const glm::i64vec3        offset               = terrain_edge_neighbor_offset(edge_index);
        const terrain_chunk_grid* p_effective_neighbor = resolve_effective_neighbor(coord.coord + offset);
        if (!p_effective_neighbor)
            continue;

        const int                   varying_axis = terrain_edge_varying_axis(edge_index);
        std::array<std::int32_t, 3> local{};
        for (int axis = 0; axis < 3; ++axis) {
            if (axis == varying_axis)
                continue;
            // This chunk sits on offset's +1 side of a fixed axis, so the neighbor's boundary
            // cell closest to us is its own index 0; symmetric for -1 -> n-1 — same rule the face
            // loop's boundary_index applies, just picked per-axis here instead of once for the
            // whole face.
            const std::int64_t offset_component   = axis == 0 ? offset.x : (axis == 1 ? offset.y : offset.z);
            local[static_cast<std::size_t>(axis)] = offset_component > 0 ? 0 : n - 1;
        }

        std::vector<terrain_material> line(static_cast<std::size_t>(n));
        for (std::int32_t i = 0; i < n; ++i) {
            local[static_cast<std::size_t>(varying_axis)] = i;
            line[static_cast<std::size_t>(i)]             = p_effective_neighbor->at(local[0], local[1], local[2], n);
        }
        halo.edges[static_cast<std::size_t>(edge_index)] = std::move(line);
    }

    // Corners: a single cell, all 3 axes fixed to whichever of the neighbor's own boundary indices
    // (0 or n-1) offset's sign selects on that axis — no varying axis at all.
    for (int corner_index = 0; corner_index < 8; ++corner_index) {
        const glm::i64vec3        offset               = terrain_corner_neighbor_offset(corner_index);
        const terrain_chunk_grid* p_effective_neighbor = resolve_effective_neighbor(coord.coord + offset);
        if (!p_effective_neighbor)
            continue;

        const std::array<std::int32_t, 3> local{
            offset.x > 0 ? 0 : n - 1,
            offset.y > 0 ? 0 : n - 1,
            offset.z > 0 ? 0 : n - 1,
        };
        halo.corners[static_cast<std::size_t>(corner_index)] = p_effective_neighbor->at(local[0], local[1], local[2], n);
    }

    return halo;
}

auto terrain_world::wz_same_level_halo_ready(terrain_chunk_coord coord) const noexcept -> bool {
    for (int face_index = 0; face_index < 6; ++face_index) {
        const terrain_chunk* neighbor = find_chunk({
            .coord = coord.coord + terrain_face_neighbor_offset(face_index),
            .lod   = coord.lod,
        });
        if (!neighbor || neighbor->stage == terrain_chunk_stage::cells_pending ||
            neighbor->stage == terrain_chunk_stage::cells_generating)
            return false;
    }
    return true;
}

auto terrain_world::build_effective_grid(const terrain_chunk& chunk) const -> terrain_chunk_grid {
    terrain_chunk_grid result = chunk.grid;
    if (chunk.coord.lod > m_layout.finest_level()) {
        const std::vector<glm::i64vec3> children = collect_resident_child_chunks(chunk.coord.coord, chunk.coord.lod);
        mask_parent_grid_for_resident_children(result, m_layout, chunk.coord.coord, children);
    }
    return result;
}

auto terrain_world::submit_mesh_job(terrain_chunk& chunk, thread_pool& pool, const terrain_material_bindings& bindings) -> void {
    const std::uint64_t        source_generation = chunk.cell_generation;
    const handle_terrain_chunk handle            = m_index.at(chunk.coord);
    terrain_chunk_grid         grid_copy         = build_effective_grid(chunk); // a worker must never touch the live grid directly
    const terrain_chunk_halo   halo              = build_halo(chunk.coord);

    const terrain_layout_params     layout             = m_layout;
    const terrain_chunk_coord       coord              = chunk.coord;
    const glm::dvec3                chunk_origin       = terrain_coord::chunk_world_origin(coord.coord, layout.cell_size(coord.lod), layout.cells_per_chunk_axis);
    std::mutex*                     mutex              = &m_completion_mutex;
    std::deque<stage_b_result>*     completions        = &m_stage_b_completions;
    const bool                      wz_build_collision = coord.lod == layout.finest_level(); // only the leaf is collidable
    const terrain_mesher_kind       mesher_kind        = m_streaming.mesher_kind;
    const terrain_albedo_debug_mode albedo_debug_mode  = m_streaming.albedo_debug_mode;

    chunk.stage = terrain_chunk_stage::mesh_generating;

    pool.submit([layout, handle, coord, chunk_origin, halo, bindings, grid = std::move(grid_copy), source_generation, mutex, completions, wz_build_collision, mesher_kind, albedo_debug_mode]() {
        perf_zone_cpu zone("terrain_mesh_chunk");

        // Only the render mesh depends on mesher_kind — collision below always uses the cube
        // face-culled geometry regardless (see terrain_mesher.hpp's own comment on
        // mesh_terrain_chunk_marching_cubes for why: physics wants exact axis-aligned cell
        // boundaries either way, and the smooth mesher's cross-chunk seams/single-material
        // trade-offs have no business leaking into collision).
        terrain_mesh_build_result mesh = mesher_kind == terrain_mesher_kind::marching_cubes
                                             ? mesh_terrain_chunk_marching_cubes(grid, layout, coord.lod, chunk_origin, halo, bindings, albedo_debug_mode)
                                             : mesh_terrain_chunk(grid, layout, coord.lod, chunk_origin, halo, bindings, albedo_debug_mode);

        // Shares the grid/halo the render mesh just used — one worker pass builds both, rather
        // than a separate job re-deriving the same face list. Empty geometry (chunk is all air)
        // leaves collider as its default-constructed, empty state (operator bool false).
        prepared_static_triangle_mesh_collision collider;
        if (wz_build_collision) {
            const terrain_collision_geometry geometry = build_terrain_collision_geometry(grid, layout, coord.lod, halo);
            if (!geometry.vertices.empty()) {
                const static_triangle_mesh_collision_desc desc{
                    .vertices       = geometry.vertices,
                    .indices        = geometry.indices,
                    .world_position = chunk_origin,
                };
                collider = physics_world::prepare_static_triangle_mesh_collision(desc);
            }
        }

        std::scoped_lock lock{*mutex};
        completions->push_back({
            .handle                 = handle,
            .coord                  = coord,
            .mesh                   = std::move(mesh),
            .collider               = std::move(collider),
            .source_cell_generation = source_generation,
        });
    });
}

// Every resident chunk (any level, any stage) — deliberately unconditional rather than only
// touching mesh_ready ones: a chunk mid-generation/mid-meshing right now already captured the old
// mesher_kind/albedo_debug_mode by value in its in-flight job, so bumping it too just means it
// gets one extra, harmless remesh immediately after that job lands, rather than needing its own
// separate invalidation path.
auto terrain_world::force_remesh_all() -> void {
    for (terrain_chunk& chunk : m_chunks.items())
        ++chunk.cell_generation;
}

auto terrain_world::set_mesher_kind(terrain_mesher_kind kind) -> void {
    if (m_streaming.mesher_kind == kind)
        return;
    m_streaming.mesher_kind = kind;
    force_remesh_all();
}

auto terrain_world::set_albedo_debug_mode(terrain_albedo_debug_mode mode) -> void {
    if (m_streaming.albedo_debug_mode == mode)
        return;
    m_streaming.albedo_debug_mode = mode;
    force_remesh_all();
}

auto terrain_world::destroy_chunk_render_state(terrain_chunk& chunk, renderer& engine, render_scene& scene) -> void {
    if (!chunk.render_object)
        return;
    if (const rendered_object_primary* old_object = scene.get(chunk.render_object))
        engine.destroy_primary_mesh(old_object->simple_mesh.mesh);
    scene.destroy(chunk.render_object);
    chunk.render_object = {};
}

auto terrain_world::update_streaming(glm::dvec3 focus, thread_pool& pool) -> void {
    // Drain Stage A: adopt each finished grid, bumping cell_generation so pump_ready_chunks knows
    // a mesh is owed. Parent coverage does not change here: cells without a committed mesh are not
    // yet an LOD replacement, including every padding-only chunk that intentionally never meshes.
    {
        std::deque<stage_a_result> drained;
        {
            std::scoped_lock lock{m_completion_mutex};
            drained.swap(m_stage_a_completions);
        }
        for (stage_a_result& result : drained) {
            terrain_chunk* chunk = m_chunks.get(result.handle);
            if (!chunk || chunk->coord != result.coord || chunk->stage != terrain_chunk_stage::cells_generating)
                continue;
            chunk->grid        = std::move(result.grid);
            chunk->depth_field = std::move(result.depth_field);
            chunk->stage       = terrain_chunk_stage::cells_ready;
            // This chunk's own data just became real for the first time. Invalidate every
            // same-level mesh whose halo depends on its boundary; this also rejects a neighbor job
            // that captured the previous generation while it was in flight.
            invalidate_chunk_mesh_and_dependents(*chunk);
        }
    }

    std::int32_t submitted_this_tick{0};
    const auto   submit_if_needed = [&](terrain_chunk_coord coord) {
        if (submitted_this_tick >= m_streaming.max_generation_jobs_per_tick)
            return;
        terrain_chunk& chunk = find_or_create_chunk(coord);
        chunk.wz_desired     = true;
        if (chunk.stage != terrain_chunk_stage::cells_pending)
            return;

        // The real generation-order dependency: a level below the coarsest can't generate until
        // every parent-level chunk its trilinear parent-sample could read from — its covering
        // parent, plus whichever face/edge/corner neighbor(s) its own position within that parent
        // requires (see compute_needed_parent_offsets) — has an already-resolved depth field to
        // refine (see submit_generation_job/sample_parent_depth_field_trilinear). Not yet ready
        // simply means wait — retried automatically next tick, since the coarsest-first loop below
        // always submits/advances every parent-level chunk before any child's own submission is
        // considered. Requiring neighbor parents too (not just the covering one) is what lets a
        // child sample real data across its parent's boundary instead of clamping to a flat,
        // independently-resolved edge value that could disagree with its sibling on the other
        // side of that boundary.
        if (coord.lod != m_layout.coarsest_level()) {
            const glm::i64vec3 parent_coord = terrain_coord::parent_chunk_coord(coord.coord, m_layout.level_ratio);
            for (const glm::i64vec3& offset : compute_needed_parent_offsets(coord.coord, parent_coord, m_layout.level_ratio)) {
                const terrain_chunk* parent = find_chunk({.coord = parent_coord + offset, .lod = coord.lod + 1});
                if (!parent || parent->stage == terrain_chunk_stage::cells_pending || parent->stage == terrain_chunk_stage::cells_generating)
                    return;
            }
        }

        submit_generation_job(coord, pool);
        ++submitted_this_tick;
    };

    // Coarsest-first: every level's desired set is computed and submitted before the next-finer
    // level's, so a child chunk's covering parent is either already resident or already queued
    // this same tick by the time the child's own submission is considered — combined with the
    // parent-readiness check in submit_if_needed above, this is what makes generation a real
    // top-down dependency instead of just a traversal-order convenience.
    //
    // Two sets per level, not one: render_desired (the configured, "what you actually see" radius)
    // and generation_desired (render_desired + 1 chunk). The extra ring guarantees every chunk in
    // the render set can obtain all six ready same-level halo snapshots without requiring those
    // neighbors to mesh, which makes the readiness gate acyclic and bounds its added startup work.
    std::vector<std::vector<glm::i64vec3>> render_desired_per_level(static_cast<std::size_t>(m_layout.level_count));
    std::vector<std::vector<glm::i64vec3>> generation_desired_per_level(static_cast<std::size_t>(m_layout.level_count));
    for (terrain_lod level = m_layout.coarsest_level(); level >= m_layout.finest_level(); --level) {
        const double       cell_size   = m_layout.cell_size(level);
        const glm::i64vec3 focus_coord = terrain_coord::chunk_coord_of_cell_index(
            terrain_coord::world_to_cell_index(focus, cell_size),
            m_layout.cells_per_chunk_axis);
        const std::int32_t radius = m_streaming.radius_chunks_per_level[static_cast<std::size_t>(level)];

        render_desired_per_level[static_cast<std::size_t>(level)] = compute_desired_set(focus_coord, radius);
        std::vector<glm::i64vec3>& generation_desired             = generation_desired_per_level[static_cast<std::size_t>(level)];
        generation_desired                                        = compute_desired_set(focus_coord, radius + 1);
        for (const glm::i64vec3& coord : generation_desired)
            submit_if_needed({.coord = coord, .lod = level});
    }

    // Anything resident below the coarsest level but outside its own freshly computed (padded)
    // generation set is no longer wanted at all — mark only; pump_ready_chunks (which has
    // renderer/render_scene) does the actual teardown, since update_streaming must stay
    // headless-safe. The coarsest level is never marked undesired — see the class comment: cheap
    // by construction, and the durable edit-log owner.
    //
    // wz_render_desired is checked separately, and uniformly across every level including the
    // coarsest (pump_ready_chunks's mesh-eligibility gate, not an existence/eviction concern) —
    // it's what keeps the padding ring generated-but-unmeshed rather than fully invisible-vs-visible
    // the same way as everything else.
    for (terrain_chunk& chunk : m_chunks.items()) {
        const std::vector<glm::i64vec3>& render_desired = render_desired_per_level[static_cast<std::size_t>(chunk.coord.lod)];
        chunk.wz_render_desired                         = std::find(render_desired.begin(), render_desired.end(), chunk.coord.coord) != render_desired.end();

        if (chunk.coord.lod == m_layout.coarsest_level())
            continue;
        const std::vector<glm::i64vec3>& generation_desired = generation_desired_per_level[static_cast<std::size_t>(chunk.coord.lod)];
        chunk.wz_desired                                    = std::find(generation_desired.begin(), generation_desired.end(), chunk.coord.coord) != generation_desired.end();
    }
}

auto terrain_world::pump_ready_chunks(glm::dvec3 focus, renderer& engine, render_scene& scene, thread_pool& pool, const terrain_material_bindings& bindings)
    -> void {
    // Drain Stage B fine-to-coarse so a child coverage transition invalidates any parent result
    // completed in the same batch before that parent can be committed. A result whose source
    // generation moved while it was in flight is discarded without touching the last committed
    // render/collider state; the eligibility loop below then submits one replacement from the
    // newest state. This coalesces arbitrarily many invalidations into at most one follow-up job.
    {
        std::deque<stage_b_result> drained;
        {
            std::scoped_lock lock{m_completion_mutex};
            drained.swap(m_stage_b_completions);
        }
        std::stable_sort(drained.begin(), drained.end(), [](const stage_b_result& a, const stage_b_result& b) noexcept {
            return a.coord.lod < b.coord.lod;
        });
        for (stage_b_result& result : drained) {
            terrain_chunk* chunk = m_chunks.get(result.handle);
            if (!chunk || chunk->coord != result.coord || chunk->stage != terrain_chunk_stage::mesh_generating)
                continue;

            const bool wz_still_wanted = chunk->wz_render_desired &&
                                         (chunk->coord.lod == m_layout.coarsest_level() || chunk->wz_desired);
            if (!wz_still_wanted || result.source_cell_generation != chunk->cell_generation) {
                chunk->stage = chunk->wz_coverage_committed ? terrain_chunk_stage::mesh_ready : terrain_chunk_stage::cells_ready;
                continue;
            }

            destroy_chunk_render_state(*chunk, engine, scene);
            if (!result.mesh.vertices.empty()) {
                const handle_mesh_asset mesh_handle =
                    engine.upload_primary_mesh_blocking(result.mesh.vertices, result.mesh.indices, result.mesh.material_dependencies);
                const double     cell_size    = m_layout.cell_size(chunk->coord.lod);
                const glm::dvec3 chunk_origin = terrain_coord::chunk_world_origin(chunk->coord.coord, cell_size, m_layout.cells_per_chunk_axis);

                rendered_object_primary object;
                object.world_anchor           = chunk_origin;
                object.simple_mesh.mesh       = mesh_handle;
                object.simple_mesh.mesh_state = render_asset_state::ready;
                chunk->render_object          = scene.create_primary(object);
            }
            chunk->stage           = terrain_chunk_stage::mesh_ready;
            chunk->mesh_generation = result.source_cell_generation;
            set_coverage_committed(*chunk, true);

            // Collider install/replace/destroy needs physics_world, only accessible from
            // pump_ready_colliders (gameplay-tick-rate) — hand it off rather than dropping it here.
            if (result.coord.lod == m_layout.finest_level())
                m_pending_collider_installs.push_back({
                    .handle                 = result.handle,
                    .collider               = std::move(result.collider),
                    .source_cell_generation = result.source_cell_generation,
                });
        }
    }

    // Retire (render-only, every level including the coarsest — wz_render_desired is meaningful
    // there too) any chunk that no longer wants to be actively rendered, regardless of whether it
    // still exists for halo/dependency purposes. wz_render_desired can go false well before
    // wz_desired does (a chunk dropping from the true render radius into the padding-only ring as
    // focus moves), or never at all for the coarsest level (whose wz_desired never goes false —
    // see the class comment). Without this, a chunk that was meshed while still render-desired
    // just kept showing its stale mesh forever once it dropped to padding-only, since the
    // existence-eviction block below only ever looks at wz_desired: a real bug (large stale
    // coarse-level cubes lingering at close range as the camera moves on) distinct from — and not
    // fixed by — the earlier neighbor-gating/masking fixes, since nothing here was ever about
    // *removing* a render object once render-desired stops being true, only about *creating* one.
    // Retirement is a two-phase coverage handoff: first stop masking coarser levels (which
    // invalidates them), but retain the old fine render mesh until the first active ancestor has
    // committed that replacement generation. This permits harmless overlap during coarsening but
    // never an uncovered interval. Resetting an idle chunk to cells_ready makes it eligible to
    // mesh again if it becomes render-desired a second time. A mesh-generating chunk keeps that
    // stage until its sole job finishes, preserving the one-job-per-chunk invariant.
    {
        std::vector<handle_terrain_chunk> to_retire;
        for (const auto& [coord, handle] : m_index) {
            if (const terrain_chunk* chunk = m_chunks.get(handle);
                chunk && (chunk->render_object || chunk->wz_coverage_committed) && !chunk->wz_render_desired)
                to_retire.push_back(handle);
        }
        for (handle_terrain_chunk handle : to_retire) {
            if (terrain_chunk* chunk = m_chunks.get(handle)) {
                set_coverage_committed(*chunk, false);
                if (chunk->render_object && wz_coarser_coverage_current(*chunk))
                    destroy_chunk_render_state(*chunk, engine, scene);
                // Preserve the one-job-per-chunk invariant. A job already running is allowed to
                // finish and will be rejected above if the chunk remains retired; resetting its
                // stage here could let a second job be submitted and make the old completion
                // indistinguishable from the new one.
                if (chunk->stage != terrain_chunk_stage::mesh_generating)
                    chunk->stage = terrain_chunk_stage::cells_ready;
            }
        }
    }

    // Evict chunks below the coarsest level that update_streaming marked !wz_desired. Never
    // applies to the coarsest level (wz_desired is meaningless for it — it persists for the whole
    // session, see the class comment). The render half begins the same coverage handoff here and
    // is torn down once a current ancestor is ready; try_finalize_chunk_eviction only actually
    // removes the chunk once that and pump_ready_colliders's collider teardown are both complete.
    {
        std::vector<handle_terrain_chunk> to_check;
        for (const auto& [coord, handle] : m_index) {
            if (coord.lod == m_layout.coarsest_level())
                continue;
            if (const terrain_chunk* chunk = m_chunks.get(handle); chunk && !chunk->wz_desired)
                to_check.push_back(handle);
        }
        for (handle_terrain_chunk handle : to_check) {
            if (terrain_chunk* chunk = m_chunks.get(handle)) {
                set_coverage_committed(*chunk, false);
                if (chunk->render_object && wz_coarser_coverage_current(*chunk))
                    destroy_chunk_render_state(*chunk, engine, scene);
            }
            try_finalize_chunk_eviction(handle);
        }
    }

    // Collect every currently-eligible chunk, then submit the ones nearest focus first, not in
    // whatever order the chunk pool happens to iterate. This budget is shared across every level
    // and gets a lot of simultaneous candidates from the same-level-neighbor/parent-generation
    // bumps above (any one chunk becoming ready or gaining/losing committed coverage can make
    // several others eligible at once). Distance ordering bounds the latency of a nearby parent
    // remask instead of letting unrelated, farther-away churn win solely because of pool iteration
    // order.
    std::vector<terrain_chunk*> eligible;
    for (terrain_chunk& chunk : m_chunks.items()) {
        // Uniform across every level, including the coarsest: a chunk in the padding-only ring
        // (generated so its inward neighbor has real data, but outside the true render radius —
        // see update_streaming) never meshes itself.
        if (!chunk.wz_render_desired)
            continue;
        if (chunk.stage != terrain_chunk_stage::cells_ready && !(chunk.stage == terrain_chunk_stage::mesh_ready && chunk.mesh_generation != chunk.cell_generation))
            continue;
        // The render set has a one-chunk generation-only padding ring, so every visible chunk's
        // six face neighbors will become ready without themselves needing to mesh. Waiting here
        // removes scheduling-dependent missing-halo guesses while retaining bounded startup work.
        if (!wz_same_level_halo_ready(chunk.coord))
            continue;
        eligible.push_back(&chunk);
    }

    const auto chunk_world_center = [&](const terrain_chunk& chunk) noexcept -> glm::dvec3 {
        const double     cell_size = m_layout.cell_size(chunk.coord.lod);
        const glm::dvec3 origin    = terrain_coord::chunk_world_origin(chunk.coord.coord, cell_size, m_layout.cells_per_chunk_axis);
        return origin + glm::dvec3{0.5 * cell_size * static_cast<double>(m_layout.cells_per_chunk_axis)};
    };
    std::sort(eligible.begin(), eligible.end(), [&](const terrain_chunk* a, const terrain_chunk* b) noexcept {
        const glm::dvec3 delta_a = chunk_world_center(*a) - focus;
        const glm::dvec3 delta_b = chunk_world_center(*b) - focus;
        return glm::dot(delta_a, delta_a) < glm::dot(delta_b, delta_b);
    });

    std::int32_t submitted_this_tick{0};
    for (terrain_chunk* p_chunk : eligible) {
        if (submitted_this_tick >= m_streaming.max_mesh_jobs_per_tick)
            break;
        submit_mesh_job(*p_chunk, pool, bindings);
        ++submitted_this_tick;
    }
}

auto terrain_world::try_finalize_chunk_eviction(handle_terrain_chunk handle) -> void {
    terrain_chunk* chunk = m_chunks.get(handle);
    if (!chunk || chunk->wz_desired || chunk->render_object || chunk->collider)
        return;
    // Cell availability is a halo dependency too. Usually every surviving rendered neighbor is
    // protected by the generation padding ring; invalidating here also keeps that invariant safe
    // under abrupt focus/radius changes.
    bump_same_level_neighbor_generation(chunk->coord);
    m_index.erase(chunk->coord);
    m_chunks.destroy(handle);
}

auto terrain_world::pump_ready_colliders(physics_world& physics) -> void {
    for (pending_collider_install& install : m_pending_collider_installs) {
        terrain_chunk* chunk = m_chunks.get(install.handle);
        if (!chunk || chunk->cell_generation != install.source_cell_generation)
            continue; // evicted/invalidated before install; the prepared collider cleans itself up
        if (!install.collider) {
            // The chunk went from having solid cells to none (e.g. dug away entirely) -- an empty
            // prepared collider can't replace_static_triangle_mesh_collision (that call leaves
            // the old collider intact on failure by design), so a genuinely empty result must be
            // destroyed explicitly instead.
            if (chunk->collider) {
                physics.destroy(chunk->collider);
                chunk->collider = {};
            }
            continue;
        }
        if (chunk->collider)
            physics.replace_static_triangle_mesh_collision(chunk->collider, std::move(install.collider));
        else
            chunk->collider = physics.create_static_triangle_mesh_collision(std::move(install.collider));
    }
    m_pending_collider_installs.clear();

    // Collider half of eviction for chunks pump_ready_chunks has already torn the render half down
    // for (or is about to, on whichever side of this call happens to run first — see
    // try_finalize_chunk_eviction for why the ordering between the two doesn't matter).
    std::vector<handle_terrain_chunk> to_check;
    for (const auto& [coord, handle] : m_index) {
        if (coord.lod != m_layout.finest_level())
            continue;
        if (const terrain_chunk* chunk = m_chunks.get(handle); chunk && !chunk->wz_desired)
            to_check.push_back(handle);
    }
    for (handle_terrain_chunk handle : to_check) {
        if (terrain_chunk* chunk = m_chunks.get(handle); chunk && chunk->collider) {
            physics.destroy(chunk->collider);
            chunk->collider = {};
        }
        try_finalize_chunk_eviction(handle);
    }
}
