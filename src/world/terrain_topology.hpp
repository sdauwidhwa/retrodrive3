#pragma once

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

    // The one hard limit on how far apart two junctions may be and still form a cylinder-graph
    // edge (link) between them — enforced in wz_junctions_connected, and *also* what
    // junctions_in_region derives its search radius from (see that function's own comment): every
    // candidate search expands the queried region by exactly this distance in every direction, so
    // any junction that could possibly satisfy this cap from somewhere inside the region is
    // guaranteed to be found. That coupling is load-bearing, not incidental — two neighboring root
    // chunks independently resolving their own topology_context only draw the identical edge for a
    // link crossing their shared boundary because both chunks' own expanded search reaches both of
    // that link's endpoints (each endpoint is within this distance of the boundary, hence within
    // this distance of *both* chunks' own footprint). A search radius smaller than this cap (e.g.
    // the old fixed-ring-of-lattice-cells approach) could silently miss a valid candidate that one
    // neighbor's search happened to reach and the other's didn't, producing exactly that
    // disagreement. Once a candidate pair is within this cap, whether it's actually accepted as an
    // edge is cylinder_edge_probability alone — an O(1) hash roll with no extra per-pair searches
    // (unlike a true k-nearest-neighbor rule, which would need a fresh bounded search per endpoint
    // per candidate — too expensive to pay for every root chunk generated).
    //
    // This value is coupled to junction_lattice_cell_size/junction_jitter_fraction, not a free
    // dial: two junctions in adjacent lattice cells (ring 1) can be as far apart as
    // sqrt(3)*(1+jitter_fraction)*junction_lattice_cell_size for a corner-adjacent pair (~612744
    // at the defaults below) — the cap needs to comfortably clear that so *most* immediate-ring
    // pairs, including diagonals, can actually connect. Dropping it well below that (e.g. to
    // reduce candidate count for performance) doesn't just shrink the world's long-range
    // connectivity, it can fall *under* the minimum possible distance between even the closest
    // neighbors, silently killing almost every link. Candidate-count growth from a large value
    // like this is real, but it's junctions_in_region/sample_raw_topology_depth's job to stay
    // cheap despite it (see the geometric pre-filter in sample_raw_topology_depth's own comment),
    // not this field's.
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

// No fixed capacity: cylinder_max_edge_length (not a hand-picked ring count) determines how far a
// search must reach, and that determines how many lattice cells end up scanned — a number that
// depends on the size of the region being searched (a single point for one-shot queries, a whole
// root chunk's footprint for chunk generation) and can't be predicted by one constant shared by
// both. A per-root-chunk heap allocation here is negligible next to the rest of that chunk's
// generation cost, and is far cheaper than the alternative of silently dropping candidates past a
// fixed cap — exactly the kind of silent incompleteness that caused two neighboring root chunks to
// disagree about a link in the first place.
using junction_neighbor_list = std::vector<located_junction>;

// One lattice cell's occupancy + jitter roll — pure function, no storage. nullopt means this cell
// has no junction. Lattice cell {0,0,0} is a deliberate exception: it always has a junction, fixed
// exactly at world position (0,0,0) rather than jittered, seed-independent — see the .cpp for why
// (a guaranteed spawn landmark in a world where real junction spacing is otherwise 100-400km).
auto junction_in_cell(const topology_params& params, glm::i64vec3 lattice_cell) noexcept -> std::optional<glm::dvec3>;

// Every occupied junction that could possibly form a cylinder-graph edge (link) reaching anywhere
// inside [region_min, region_max] — scans every lattice cell overlapping that box expanded by
// cylinder_max_edge_length in every direction (see that field's own comment for why this exact
// margin, and not some smaller hand-picked ring, is what makes two neighboring root chunks agree).
// A degenerate box (region_min == region_max, a single point) is what the junctions_near
// convenience wrapper below uses for one-shot/test-facing queries.
auto junctions_in_region(const topology_params& params, glm::dvec3 region_min, glm::dvec3 region_max) noexcept -> junction_neighbor_list;

// Convenience point form of junctions_in_region — see that function's own comment for why chunk
// generation calls resolve_topology_context with a whole region instead of a single point.
auto junctions_near(const topology_params& params, glm::dvec3 world_position) noexcept -> junction_neighbor_list;

// A cylinder-graph edge with its bend offset already resolved — both depend only on the pair of
// junctions, never on a query position, so resolve_topology_context computes them once per chunk
// instead of once per cell (see that function's own comment). reject_radius is likewise resolved
// once per edge rather than once per (edge, cell) pair — see sample_raw_topology_depth's own
// comment for how it's used to cheaply skip the expensive curve-distance computation for the
// overwhelming majority of a chunk's candidate edges that have nothing to do with a given cell.
struct topology_edge {
    glm::dvec3 pos_a{0.0};
    glm::dvec3 pos_b{0.0};
    glm::dvec3 bend_offset{0.0};
    double       reject_radius{0.0};
};

struct topology_context {
    // A soft safety valve, not a hard capacity limit (edges is a vector, nothing is silently
    // dropped below this count) — guards only against a pathological seed/parameter combination
    // (e.g. a very high cylinder_edge_probability with a dense junction cluster) producing an
    // unreasonably large per-cell edge-distance test list; ordinary seeds stay far under this.
    static constexpr std::size_t max_edges = 256;

    junction_neighbor_list      junctions;
    std::vector<topology_edge> edges;
};

// Resolves the fixed set of nearby junctions and connected cylinder edges once for an entire
// region — one root (coarsest-level) chunk's full [region_min, region_max] footprint, not just its
// center point — rather than once per cell: every cell within such a region shares the same
// nearby-junction/edge set, so recomputing junctions_in_region's lattice scan and
// wz_junctions_connected's O(k^2) pair decisions from scratch for each of a chunk's ~32000 cells
// wastes that same factor of redundant work.
//
// Searching the whole box (not a single representative point) is what makes two neighboring root
// chunks agree on a link between two junctions: junctions_in_region expands [region_min,
// region_max] by cylinder_max_edge_length in every direction before scanning, so any junction that
// could possibly reach a link into this chunk's territory is found, *including one that actually
// lives inside a neighboring root chunk*. A link whose curve crosses the shared boundary between
// two chunks has both endpoints within cylinder_max_edge_length of any point on that boundary —
// hence within cylinder_max_edge_length of *both* chunks' own footprints — so both chunks'
// independently expanded searches reach both endpoints and both sides resolve the identical edge
// (wz_junctions_connected/cylinder_bend_offset are pure functions of the junction pair alone, never
// of which chunk is asking). The single-point overloads below (one-shot/test-facing queries) pass
// region_min == region_max, which is still correct — just a smaller box to expand.
auto resolve_topology_context(const topology_params& params, glm::dvec3 region_min, glm::dvec3 region_max) noexcept -> topology_context;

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
