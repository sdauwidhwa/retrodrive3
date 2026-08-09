#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include <glm/ext/vector_double3.hpp>
#include <glm/ext/vector_float3.hpp>
#include <glm/ext/vector_int3_sized.hpp>

// The world's topology: a "sponge/web cluster" of exactly 3 root biomes — void_space, cylinder, and
// conjunction (a junction hub) — deliberately not a planet. Cylinders are ~30km-diameter solid,
// gently curved edges connecting conjunction nodes ("junctions": the graph's vertices; "conjunction"
// is the biome tag you're in when inside one). Nothing here is ever stored as a chunk or a
// precomputed graph: every function is a pure function of (seed, position), safe to call
// independently from concurrent background-thread-pool workers — the junction lattice and cylinder
// graph are derived on demand from local, bounded neighborhood queries, never from a separately
// materialized global structure.
namespace terrain_topology {

enum class root_biome : std::uint8_t { void_space, cylinder, conjunction };

// One step of the fractal displacement pyramid (see refine_topology_depth) — coarsest first.
struct pyramid_level {
    double cell_size{1.0};
    double amplitude{0.0};
};

// Runtime-tunable, not compile-time constants — freely retunable without touching any other type,
// matching terrain_layout_params/terrain_generation_params's own convention.
struct topology_params {
    std::uint64_t seed{0};

    // The junction lattice: a coarse spatial hash grid with probabilistic per-cell occupancy and a
    // jittered position that always stays strictly inside its own cell — what makes a fixed-ring
    // neighbor search exact (a junction can never be found "one cell over" from where its lattice
    // cell says it should be).
    double junction_lattice_cell_size{262144.0}; // 2^18 m, the power-of-2 point closest to ~200km
    double junction_occupancy_probability{0.45};
    double junction_jitter_fraction{0.35}; // fraction of the cell's own size the jitter may range over

    // How many lattice cells out (per axis) junctions_near/the k-nearest search scans — bounded and
    // symmetric, the accepted stand-in for an unbounded k-NN graph. junction_neighbor_list's fixed
    // capacity (27 = (2*1+1)^3) is sized for this default; raising it requires raising that capacity
    // too (see terrain_topology.cpp), or candidates beyond it are silently dropped.
    std::int64_t neighbor_ring_cells{1};

    // Cylinder-graph edges: a candidate pair already found within the same neighbor_ring_cells
    // search (so already mutually within a couple lattice cells, well under this cap) is accepted
    // as an edge by a single deterministic hash roll of the canonically-ordered pair — the sparsity
    // knob is cylinder_edge_probability alone, an O(1) test with no extra per-pair searches (unlike
    // a true k-nearest-neighbor rule, which would need a fresh bounded search per endpoint per
    // candidate — too expensive to pay for every cell classified, including macro's cheap tier).
    double cylinder_max_edge_length{600000.0};
    double cylinder_edge_probability{0.35};

    double cylinder_radius{15000.0};     // ~30km diameter / 2 — solid volume, not a hollow shell
    double junction_hub_radius{22500.0}; // 1.5x cylinder_radius, so a hub bulges out past its tubes
    double cylinder_bend_fraction{0.12}; // "slightly curved, bendable": bend offset as a fraction of edge length

    // Coarsest first; ratio 4 between levels, amplitude = 0.375 * cell_size uniformly. Lines up 1:1
    // with terrain_layout_params's 8 LOD levels (coarsest pyramid entry <-> coarsest terrain level,
    // ..., finest pyramid entry <-> leaf) — see pyramid_level_index_for_terrain_level. Each terrain
    // level therefore does exactly one incremental refine_topology_depth step on top of its parent
    // level's already-resolved depth, never a re-walk of every coarser level from scratch.
    std::vector<pyramid_level> pyramid_levels{
        pyramid_level{.cell_size = 4096.0, .amplitude = 1536.0},
        pyramid_level{.cell_size = 1024.0, .amplitude = 384.0},
        pyramid_level{.cell_size = 256.0, .amplitude = 96.0},
        pyramid_level{.cell_size = 64.0, .amplitude = 24.0},
        pyramid_level{.cell_size = 16.0, .amplitude = 6.0},
        pyramid_level{.cell_size = 4.0, .amplitude = 1.5},
        pyramid_level{.cell_size = 1.0, .amplitude = 0.375},
        pyramid_level{.cell_size = 0.25, .amplitude = 0.09375},
    };
};

struct located_junction {
    glm::dvec3   position{0.0};
    glm::i64vec3 lattice_cell{0};
};

// Fixed-capacity, no heap allocation — see topology_params::neighbor_ring_cells for the coupling
// between that field and this capacity.
struct junction_neighbor_list {
    static constexpr std::size_t capacity = 27;
    std::array<located_junction, capacity> items{};
    std::size_t                            count{0};

    auto begin() const noexcept {
        return items.begin();
    }
    auto end() const noexcept {
        return items.begin() + static_cast<std::ptrdiff_t>(count);
    }
};

// One lattice cell's occupancy + jitter roll — pure function, no storage. nullopt means this cell
// has no junction. Lattice cell {0,0,0} is a deliberate exception: it always has a junction, fixed
// exactly at world position (0,0,0) rather than jittered, seed-independent — see the .cpp for why
// (a guaranteed spawn landmark in a world where real junction spacing is otherwise 100-400km).
auto junction_in_cell(const topology_params& params, glm::i64vec3 lattice_cell) noexcept -> std::optional<glm::dvec3>;

// Every occupied junction within neighbor_ring_cells lattice cells of world_position's own cell.
auto junctions_near(const topology_params& params, glm::dvec3 world_position) noexcept -> junction_neighbor_list;

// A cylinder-graph edge with its bend offset already resolved — both depend only on the pair of
// junctions, never on a query position, so resolve_topology_context computes them once per chunk
// instead of once per cell (see that function's own comment).
struct topology_edge {
    glm::dvec3 pos_a{0.0};
    glm::dvec3 pos_b{0.0};
    glm::dvec3 bend_offset{0.0};
};

// Fixed-capacity, no heap allocation. max_edges is a generous empirical cap on how many of
// junction_neighbor_list's candidates' pairs actually pass wz_junctions_connected's distance
// cutoff and hash roll; edges beyond it are silently dropped, same pattern as
// junction_neighbor_list's own candidate cap.
struct topology_context {
    static constexpr std::size_t max_edges = 128;

    junction_neighbor_list                junctions;
    std::array<topology_edge, max_edges> edges{};
    std::size_t                            edge_count{0};
};

// Resolves the fixed set of nearby junctions and connected cylinder edges once for an entire
// region no larger than a chunk (macro chunks are ~2km across, detail chunks ~16m — both minuscule
// next to a ~262km junction_lattice_cell_size), rather than once per cell: every cell within such a
// region shares the same nearby-junction/edge set, so recomputing junctions_near's lattice scan and
// wz_junctions_connected's O(k^2) pair decisions from scratch for each of a chunk's ~32000 cells
// wastes that same factor of redundant work. representative_point can be any point inside the
// region (e.g. its center) — uses the same neighbor_ring_cells search radius junctions_near does,
// centered on representative_point rather than each individual cell. A region that happens to
// straddle a lattice-cell boundary can in principle see a cell near its far edge miss a candidate
// its own (uncached) neighbor_ring_cells search would have found one ring further out — accepted
// as part of the same "fixed search radius, occasionally under-connects" approximation the cylinder
// graph's edge rule already makes elsewhere (see topology_params::cylinder_max_edge_length), not a
// new class of inaccuracy, and negligible given a chunk is at most ~1% of one lattice cell across.
auto resolve_topology_context(const topology_params& params, glm::dvec3 representative_point) noexcept -> topology_context;

// Symmetric: (a,b) and (b,a) always agree (a hard distance cap plus one hash roll of the
// canonically-ordered pair — see cylinder_max_edge_length/cylinder_edge_probability above). The
// accepted, O(1)-per-pair stand-in for an unbounded k-NN graph.
auto wz_junctions_connected(const topology_params& params, glm::i64vec3 cell_a, glm::dvec3 pos_a, glm::i64vec3 cell_b,
                           glm::dvec3 pos_b) noexcept -> bool;

// Deterministic per-edge quadratic-Bezier control-point offset (the "bend"), keyed by the
// canonically-ordered pair of lattice cells — agrees regardless of which endpoint is passed first.
auto cylinder_bend_offset(const topology_params& params, glm::i64vec3 cell_a, glm::dvec3 pos_a, glm::i64vec3 cell_b,
                          glm::dvec3 pos_b) noexcept -> glm::dvec3;

// Nearest point on the curved (quadratic Bezier), end-clamped axis to world_position — chord
// projection for an initial guess, then 2 fixed Newton refinement iterations. Clamping to [0,1]
// gives capsule-like rounded caps at both ends, matching cylinder_radius even right at a junction.
auto nearest_point_on_cylinder_axis(glm::dvec3 pos_a, glm::dvec3 pos_b, glm::dvec3 bend_offset,
                                    glm::dvec3 world_position) noexcept -> glm::dvec3;

struct topology_depth {
    double     hub_depth{-1e300};
    double     cylinder_depth{-1e300};
    glm::dvec3 hub_center{0.0};
    glm::dvec3 cylinder_axis_point{0.0};
};

// Compact per-cell storage for a chunk's depth field (terrain_chunk::depth_field) — exactly the
// fields refine_topology_depth actually reads from a parent (hub_depth, cylinder_depth, hub_center;
// never cylinder_axis_point — cylinder refinement noise samples world_position directly, not a
// point relative to the axis), at float precision. Both are safe here: this value is a decorative
// noise-cascade input, not exact collision geometry, and a chunk's own topology_sample (with full
// double precision and cylinder_axis_point) is still computed fresh from the *unrounded* result at
// generation time — only what gets handed down to the next finer level is rounded. Storing the
// full double-precision topology_depth per cell at the 32^3 resolution every non-leaf level needs
// was observedly enough to reach multi-gigabyte resident memory; this cuts that by ~69%.
struct topology_depth_field_entry {
    float     hub_depth{-1e30f};
    float     cylinder_depth{-1e30f};
    glm::vec3 hub_center{0.0f};
};

// Level 0: one bounded, O(1)-in-world-size query — nearest junction hub-sphere depth and nearest
// cylinder-capsule depth, independently. Zero fbm noise: this is the cheap topology-only signal
// classify_macro_material stops at. Convenience one-shot form: resolves its own context internally
// — fine for tests/single queries, but every candidate/edge decision this makes is thrown away
// after one call. The perf-critical chunk-generation path resolves a topology_context once instead
// and calls the overload below per cell.
auto sample_raw_topology_depth(const topology_params& params, glm::dvec3 world_position) noexcept -> topology_depth;

// As above, but reusing an already-resolved context (see resolve_topology_context) — no lattice
// hashing, no edge-connectivity decisions, just distance/depth math over its small precomputed
// candidate list.
auto sample_raw_topology_depth(const topology_context& context, const topology_params& params, glm::dvec3 world_position) noexcept
    -> topology_depth;

// One step of the fractal displacement pyramid: refines parent's depth with noise gated by how
// close parent's depth already is to this level's own boundary band (see terrain_topology.cpp for
// the exact formula) — not flat independent-octave summing. A zero gate leaves depth bit-identical,
// which is what lets sample_topology stop early once nothing is changing.
auto refine_topology_depth(const topology_params& params, int level_index, glm::dvec3 world_position,
                           const topology_depth& parent) noexcept -> topology_depth;

// How many coarsest-first pyramid_levels a caller sampling no finer than min_cell_size should walk
// — used by the one-shot/test-facing sample_topology overloads below, not by the per-terrain-level
// generation path (see pyramid_level_index_for_terrain_level for that).
auto pyramid_level_count_for_cell_size(const topology_params& params, double min_cell_size) noexcept -> int;

// The 1:1 terrain-LOD-level <-> pyramid-level mapping the generation cascade actually uses: terrain
// level L (0 = leaf .. level_count-1 = coarsest) always does exactly one refine_topology_depth step
// with pyramid_levels[pyramid_level_index_for_terrain_level(level_count, L)] on top of its parent
// level's already-resolved depth (or, at the coarsest level, on top of the raw
// sample_raw_topology_depth query). Requires pyramid_levels.size() == level_count.
inline auto pyramid_level_index_for_terrain_level(int level_count, int terrain_level) noexcept -> int {
    return level_count - 1 - terrain_level;
}

struct topology_sample {
    double     depth{0.0};
    root_biome biome{root_biome::void_space};
    glm::dvec3 nearest_center{0.0};
};

// Unions hub/cylinder depth by "biggest depth wins" and classifies the root biome — the tail end of
// walk_pyramid, exposed on its own for the per-terrain-level generation cascade
// (terrain_world::submit_generation_job), which resolves its own topology_depth one level at a time
// (root query or parent-field sample, then exactly one refine_topology_depth step) rather than
// walking the whole pyramid in one call.
auto topology_sample_from_depth(const topology_depth& depth) noexcept -> topology_sample;

// Walks sample_raw_topology_depth then up to level_count refinement steps (with the bit-exact early
// exit), unions hub/cylinder depth by "biggest depth wins", and classifies the root biome.
// Convenience one-shot form — resolves its own context internally, see sample_raw_topology_depth's
// analogous one-shot/context-reusing pair above for why the chunk-generation path uses the overload
// below instead.
auto sample_topology(const topology_params& params, glm::dvec3 world_position, int level_count) noexcept -> topology_sample;

// As above, but reusing an already-resolved context (see resolve_topology_context) — the fast path
// terrain_world.cpp's per-chunk generation job actually calls, once per cell after resolving the
// context once per chunk.
auto sample_topology(const topology_context& context, const topology_params& params, glm::dvec3 world_position, int level_count) noexcept
    -> topology_sample;

} // namespace terrain_topology
