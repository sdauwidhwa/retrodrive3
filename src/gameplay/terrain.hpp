#pragma once

#include "core/deterministic_generation_cache.hpp"
#include "core/task_group.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <glm/common.hpp>
#include <glm/ext/vector_double3.hpp>
#include <glm/ext/vector_float3.hpp>

class thread_pool;

namespace terrain_system {

// Part of the world format: generation detail and chunk addresses use this. Changing it changes the build ID.
constexpr size_t        k_chunk_size_in_cells    = 32;
constexpr size_t        k_chunk_size_in_vertices = k_chunk_size_in_cells + 1;
constexpr double        k_cell_size_in_meters    = 0.25;
inline constexpr double k_lod0_chunk_size_in_meters =
    static_cast<double>(k_chunk_size_in_cells) * k_cell_size_in_meters;

struct chunk_id {
    int     lod;
    // Coordinates are always measured in LOD0-chunk units. A valid coordinate is aligned to
    // 2^lod, so the same id remains an exact integer address at every world scale.
    int64_t z;
    int64_t y;
    int64_t x;

    constexpr auto operator==(const chunk_id&) const noexcept -> bool = default;

    [[nodiscard]] constexpr auto get_childs() const noexcept -> std::array<chunk_id, 8> {
        const int     child_lod  = lod - 1;
        const int64_t child_span = int64_t{1} << child_lod;
        return {
            {{child_lod, z, y, x},
             {child_lod, z, y, x + child_span},
             {child_lod, z, y + child_span, x},
             {child_lod, z, y + child_span, x + child_span},
             {child_lod, z + child_span, y, x},
             {child_lod, z + child_span, y, x + child_span},
             {child_lod, z + child_span, y + child_span, x},
             {child_lod, z + child_span, y + child_span, x + child_span}}
        };
    }

    [[nodiscard]] constexpr auto get_parent() const noexcept -> chunk_id {
        const int parent_lod = lod + 1;
        return {.lod = parent_lod,
                .z   = align_to_lod(z, parent_lod),
                .y   = align_to_lod(y, parent_lod),
                .x   = align_to_lod(x, parent_lod)};
    }

    [[nodiscard]] constexpr auto get_root() const noexcept -> chunk_id {
        constexpr int root_lod = 15;
        return {.lod = root_lod,
                .z   = align_to_lod(z, root_lod),
                .y   = align_to_lod(y, root_lod),
                .x   = align_to_lod(x, root_lod)};
    }

    struct hasher {
        [[nodiscard]] constexpr auto operator()(const chunk_id& id) const noexcept -> size_t {
            uint64_t hash = mix(static_cast<uint64_t>(id.x));
            hash          = mix(hash ^ static_cast<uint64_t>(id.y));
            hash          = mix(hash ^ static_cast<uint64_t>(id.z));
            hash          = mix(hash ^ static_cast<uint64_t>(id.lod));
            if constexpr (sizeof(size_t) < sizeof(uint64_t))
                hash ^= hash >> 32;
            return static_cast<size_t>(hash);
        }

    private:
        [[nodiscard]] static constexpr auto mix(uint64_t value) noexcept -> uint64_t {
            value ^= value >> 30;
            value *= 0xbf58476d1ce4e5b9ULL;
            value ^= value >> 27;
            value *= 0x94d049bb133111ebULL;
            return value ^ (value >> 31);
        }
    };

private:
    [[nodiscard]] static constexpr auto align_to_lod(int64_t coordinate, int target_lod) noexcept -> int64_t {
        const int64_t span = int64_t{1} << target_lod;
        return coordinate & -span;
    }
};

using chunk_distance_map = std::unordered_map<chunk_id, double, chunk_id::hasher>;
using chunk_id_set       = std::unordered_set<chunk_id, chunk_id::hasher>;

template <typename TCell, size_t k_size>
struct array3d {
    TCell data[k_size][k_size][k_size];
};

[[nodiscard]] constexpr auto cell_size_in_meters(int lod) noexcept -> double {
    return k_cell_size_in_meters * static_cast<double>(int64_t{1} << lod);
}

[[nodiscard]] constexpr auto chunk_span_in_meters(int lod) noexcept -> double {
    return static_cast<double>(k_chunk_size_in_cells) * cell_size_in_meters(lod);
}

[[nodiscard]] constexpr auto chunk_origin_in_meters(chunk_id id) noexcept -> glm::dvec3 {
    return {static_cast<double>(id.x) * k_lod0_chunk_size_in_meters,
            static_cast<double>(id.y) * k_lod0_chunk_size_in_meters,
            static_cast<double>(id.z) * k_lod0_chunk_size_in_meters};
}

struct chunk_lookup {
    chunk_id id;
    int      local_z;
    int      local_y;
    int      local_x;
};

[[nodiscard]] auto locate(glm::dvec3 world_position, int lod) noexcept -> chunk_lookup;

// Large-scale topology. LOD15 is the unperturbed web; lower checkpoint LODs add successively
// smaller continuous noise bands to its signed-distance field.
inline constexpr double k_junction_grid_cell_size = 150000.0;
inline constexpr double k_junction_radius         = 25000.0;
inline constexpr double k_link_radius             = 15000.0;
inline constexpr double k_link_max_length         = 220000.0;
inline constexpr double k_link_spawn_chance       = 0.5;

struct terrain_noise_layer {
    int      lod;
    double   wavelength_meters;
    double   amplitude_meters;
    uint64_t salt;
};

// Each band is deliberately large enough to be visible at its checkpoint, but remains below one
// cell of the preceding checkpoint. The octave at (for example) LOD12 therefore reshapes LOD15
// without erasing its large-scale web, and LOD9 adds a smaller shape on top of that result.
inline constexpr std::array<terrain_noise_layer, 5> k_terrain_noise_layers{
    {
     {12, 32768.0, 6000, 0x12ULL},
     {9, 4096.0, 384.0, 0x09ULL},
     {6, 512.0, 48.0, 0x06ULL},
     {3, 64.0, 6.0, 0x03ULL},
     {0, 8.0, 0.75, 0x00ULL},
     }
};

struct lod15_meta_list_junction {
    std::vector<glm::dvec3> junction_centers;
};

struct lod15_meta_list_links {
    std::vector<std::array<glm::dvec3, 2>> links;
};

[[nodiscard]] auto generate_junctions_near(uint64_t seed, glm::dvec3 min_corner, glm::dvec3 max_corner)
    -> lod15_meta_list_junction;
[[nodiscard]] auto generate_links(uint64_t seed, const lod15_meta_list_junction& junctions)
    -> lod15_meta_list_links;
[[nodiscard]] auto distance_to_web(glm::dvec3                      point,
                                   const lod15_meta_list_junction& junctions,
                                   const lod15_meta_list_links&    links) noexcept -> double;
// The generated field without edits, with noise bands up to detail_lod.
[[nodiscard]] auto generated_signed_distance(uint64_t seed, glm::dvec3 position, int detail_lod) -> double;
// Of the LOD0 generated field, by central differences over step.
[[nodiscard]] auto generated_gradient(uint64_t seed, glm::dvec3 position, double step) -> glm::dvec3;
// Newton steps along the gradient onto the LOD0 generated surface; empty where they do not settle.
[[nodiscard]] auto project_to_generated_surface(uint64_t seed, glm::dvec3 position, double step, int iterations) -> std::optional<glm::dvec3>;
[[nodiscard]] auto lattice_hash(uint64_t seed, int64_t x, int64_t y, int64_t z, uint64_t salt) noexcept -> uint64_t;
// Smooth noise from -1 to 1 over a lattice of the wavelength.
[[nodiscard]] auto value_noise(uint64_t seed, glm::dvec3 position, double wavelength, uint64_t salt) noexcept -> double;
// The random values behind the generated field at a position, from the root down to LOD0.
[[nodiscard]] auto describe_generation(uint64_t seed, glm::dvec3 position) -> std::string;

// Gravity and air come from the generated rock blurred by a sphere of k_environment_kernel_radius,
// stored per LOD12 chunk on its cell corners. Terraform edits do not change them.
inline constexpr int    k_environment_lod                 = 12;
inline constexpr double k_environment_node_spacing        = cell_size_in_meters(k_environment_lod);
inline constexpr double k_environment_kernel_radius       = 4 * k_environment_node_spacing;
inline constexpr double k_environment_surface_gravity     = 9.81;
inline constexpr double k_environment_gravity_plateau     = 0.25; // Fraction of the radius with full gravity.
inline constexpr double k_environment_surface_pressure    = 101325.0;
inline constexpr double k_environment_surface_temperature = 288.15;
inline constexpr double k_environment_edge_temperature    = 200.0;
inline constexpr double k_environment_scale_height        = k_environment_kernel_radius / 2;
inline constexpr double k_environment_air_molar_mass      = 0.02897;
inline constexpr double k_sea_level_air_density           = 1.225;

struct environment_reading {
    glm::dvec3 gravity{};         // Metres per second squared.
    double     blurred_density{}; // 0 in open space, 1 deep in rock.
    double     altitude{};        // Above the blurred surface, within the kernel radius.
    double     pressure{};        // Pascals.
    double     temperature{};     // Kelvin.
    double     air_density{};     // Kilograms per cubic metre.
};

// Deterministic for a seed and position. The first reading in an LOD12 chunk generates it.
[[nodiscard]] auto environment_at(uint64_t seed, glm::dvec3 position) -> environment_reading;
// The altitude above a flat surface at which a sphere kernel's blurred density equals the value.
[[nodiscard]] auto environment_altitude(double blurred_density) -> double;

using terrain_edit_id = uint64_t;

enum class terraform_operation : uint8_t {
    add_solid,
    remove_solid,
    count,
};

// Terraforming is stored as sparse, deterministic CSG commands. Generated chunks are disposable
// caches. Once there are many commands, baking keeps their effect as terrain_volumes and drops them.
struct terrain_edit {
    terrain_edit_id     id;
    terraform_operation operation;
    glm::dvec3          center;
    double              radius;
    uint8_t             material{0};
};

struct terrain_extraction_result {
    terrain_edit_id edit_id{};
    // A midpoint-sampled estimate of solid volume that was inside the removal brush immediately
    // before the edit. Consumers can convert this to mass using the material's bulk density.
    double          estimated_removed_volume_m3{};
    double          sample_spacing_meters{};
    uint32_t        samples_inside_brush{};
};

enum class chunk_content : uint8_t {
    empty,
    solid,
    surface,
    count,
};

// Marching operates on signed values at lattice vertices, while gameplay density is a distinct
// cell-centred volume-fraction approximation. Keeping them separate removes the old semantic
// mismatch where one uint8 array was treated as both things.
inline constexpr double k_sdf_units_per_cell = 256.0;

struct chunk_surface_data {
    array3d<int16_t, k_chunk_size_in_vertices> signed_distance{};
    array3d<uint8_t, k_chunk_size_in_cells>    density{};
};

struct chunk {
    chunk_content                             m_content{chunk_content::empty};
    std::shared_ptr<const chunk_surface_data> m_surface;
    uint64_t                                  m_version{1};
    uint64_t                                  m_source_revision{0};

    [[nodiscard]] auto density_at(int z, int y, int x) const noexcept -> uint8_t {
        if (m_content == chunk_content::empty)
            return 0;
        if (m_content == chunk_content::solid)
            return 255;
        return m_surface->density.data[z][y][x];
    }

    [[nodiscard]] auto signed_distance_at(int z, int y, int x, int lod) const noexcept -> float {
        const float saturated = static_cast<float>(cell_size_in_meters(lod) * 127.0);
        if (m_content == chunk_content::empty)
            return saturated;
        if (m_content == chunk_content::solid)
            return -saturated;
        return static_cast<float>(m_surface->signed_distance.data[z][y][x]) /
               static_cast<float>(k_sdf_units_per_cell) * static_cast<float>(cell_size_in_meters(lod));
    }
};

// A chunk's encoded lattice after every edit up to watermark, where it differs from the generated
// field. runs alternates samples skipped and samples stored, in z, y, x order; values holds the
// stored ones. Generation starts from it and applies only later edits. Encoding and the CSG
// operators are monotone, so the result equals applying every edit to the generated field.
struct baked_chunk {
    chunk_id              id;
    terrain_edit_id       watermark{};
    std::vector<uint32_t> runs;
    std::vector<int16_t>  values;
};
struct terrain_box {
    glm::dvec3 minimum{0}, maximum{0};
};
// What baking keeps of dropped edits: the chunks they changed, and the boxes they covered, where
// replicas need authoritative snapshots.
struct terrain_volumes {
    std::vector<baked_chunk> chunks;
    std::vector<terrain_box> boxes;
};

[[nodiscard]] auto generate_terrain_chunk(uint64_t                      seed,
                                          chunk_id                      id,
                                          std::span<const terrain_edit> edits,
                                          uint64_t                      source_revision,
                                          const baked_chunk*            p_baked = nullptr) -> chunk;

// With an edit, a replica applies it and generates the terrain itself. Without one the box covers
// baked terrain, and chunks overlapping it come from the server as authoritative snapshots.
struct authoritative_region {
    uint64_t                    revision{};
    uint64_t                    tick{};
    glm::dvec3                  minimum{0};
    glm::dvec3                  maximum{0};
    std::optional<terrain_edit> edit;
};
struct authoritative_chunk {
    chunk_id id;
    uint64_t revision{};
    chunk    value;
};
auto        valid_chunk_id(chunk_id id) noexcept -> bool;
auto        valid_region(const authoritative_region& region) noexcept -> bool;
inline auto serial_valid(const chunk_id& id) noexcept -> bool { return valid_chunk_id(id); }
inline auto serial_valid(const authoritative_region& region) noexcept -> bool { return valid_region(region); }
auto        serial_valid(const terrain_edit& edit) noexcept -> bool;
auto        serial_valid(const terrain_extraction_result& result) noexcept -> bool;
auto        serial_valid(const chunk& value) noexcept -> bool;
auto        serial_valid(const baked_chunk& value) noexcept -> bool;
class authoritative_chunk_pending : public std::exception {
public:
    auto what() const noexcept -> const char* override { return "authoritative terrain snapshot pending"; }
};

class world {
public:
    explicit world(uint64_t seed = 0, bool replica = false) noexcept
        : m_seed(seed)
        , m_replica(replica) {}
    [[nodiscard]] auto seed() const noexcept -> uint64_t { return m_seed; }
    [[nodiscard]] auto edits_snapshot() const -> std::vector<terrain_edit>;
    [[nodiscard]] auto edit_count() const -> size_t;
    [[nodiscard]] auto next_edit_id() const -> terrain_edit_id;
    [[nodiscard]] auto volumes_snapshot() const -> terrain_volumes;
    // Changes whenever baking completes, so savers know when to write volumes again.
    [[nodiscard]] auto volumes_revision() const -> uint64_t;
    // An empty authority takes saved terrain with its edit IDs. Returns the regions a replica
    // replays: one per baked box, then one per edit, numbered from the first revision.
    auto               restore(std::span<const terrain_edit> edits, terrain_volumes volumes, terrain_edit_id next_edit_id) -> std::vector<authoritative_region>;
    // Once threshold edits exist, bakes every chunk they influence, then drops them. With a pool, up
    // to budget chunks are runtime jobs in jobs at a time; without, budget chunks bake in the call.
    // Returns the regions of the baked boxes when a bake completes.
    auto               bake_step(size_t budget, size_t threshold, thread_pool* p_workers = nullptr, task_group* p_jobs = nullptr) -> std::vector<authoritative_region>;
    [[nodiscard]] auto can_generate_locally(chunk_id id) const -> bool;
    [[nodiscard]] auto required_authoritative_revision(chunk_id id) const -> uint64_t;
    [[nodiscard]] auto missing_authoritative_chunks(const chunk_distance_map& requested) const -> std::vector<std::pair<chunk_id, double>>;
    auto               apply_authoritative_region(const authoritative_region& value) -> void;
    auto               apply_authoritative_chunk(const authoritative_chunk& value) -> bool;

    // The expensive build occurs outside m_lock. The returned chunk is a cheap immutable snapshot
    // (its surface payload is shared), so render workers never retain pointers into a live map.
    [[nodiscard]] auto get_or_create_chunk(chunk_id id) -> chunk;
    // Root topology is a prerequisite shared by every chunk inside one LOD15 root. Partition
    // workers prepare it as its own job so chunk workers never block waiting for another worker.
    auto               prepare_generation_root(chunk_id id) const -> void;
    [[nodiscard]] auto generation_root_is_ready(chunk_id id) const -> bool;
    [[nodiscard]] auto try_get_chunk(chunk_id id) const -> std::optional<chunk>;
    // The authority's current chunk, built without entering the cache, for users that keep only
    // what they derive from it. chunk_source_revision tells whether that is still current.
    [[nodiscard]] auto build_chunk(chunk_id id) const -> chunk;
    [[nodiscard]] auto chunk_source_revision(chunk_id id) const -> uint64_t;
    // Conservative: false only when no surface, edited or generated, lies within reach of point.
    [[nodiscard]] auto surface_may_be_near(glm::dvec3 point, double reach) const -> bool;
    [[nodiscard]] auto chunk_is_current(chunk_id id) const -> bool;

    // Publication/edit notifications let loading and clients sleep when nothing changed. Chunk
    // snapshots still require the map lock; these counters do not expose mutable cache storage.
    [[nodiscard]] auto data_revision() const noexcept -> uint64_t { return m_data_revision.load(std::memory_order_acquire); }
    [[nodiscard]] auto edit_revision() const noexcept -> uint64_t { return m_edit_revision.load(std::memory_order_acquire); }

    [[nodiscard]] auto sample_signed_distance(glm::dvec3 world_position, int detail_lod = 0) const -> double;

    auto               terraform_sphere(glm::dvec3          center,
                                        double              radius,
                                        terraform_operation operation,
                                        uint8_t             material = 0) -> terrain_edit_id;
    [[nodiscard]] auto extract_sphere(glm::dvec3 center, double radius, uint32_t samples_per_axis = 24, thread_pool* p_workers = nullptr)
        -> terrain_extraction_result;

private:
    struct generation_input {
        std::vector<terrain_edit>          edits;
        uint64_t                           revision;
        std::shared_ptr<const baked_chunk> baked;
    };
    struct bake_job {
        terrain_edit_id          watermark{};
        std::vector<chunk_id>    pending;
        std::vector<terrain_box> boxes;
        size_t                   running{};
    };

    struct chunk_generation_key {
        chunk_id id;
        uint64_t revision;

        auto operator==(const chunk_generation_key&) const noexcept -> bool = default;

        struct hasher {
            [[nodiscard]] auto operator()(const chunk_generation_key& key) const noexcept -> size_t {
                const size_t a = chunk_id::hasher{}(key.id);
                const size_t b = std::hash<uint64_t>{}(key.revision);
                return a ^ (b + 0x9e3779b97f4a7c15ULL + (a << 6) + (a >> 2));
            }
        };
    };

    [[nodiscard]] auto capture_generation_input_locked(chunk_id id, terrain_edit_id up_to = UINT64_MAX) const -> generation_input;
    [[nodiscard]] auto sample_authority(glm::dvec3 position, int detail_lod, std::span<const terrain_edit> edits) const -> double;
    auto               register_edit_locked(const terrain_edit& edit) -> void;
    [[nodiscard]] auto required_revision_locked(chunk_id id) const -> uint64_t;

    uint64_t                                                                                  m_seed;
    mutable std::mutex                                                                        m_lock;
    deterministic_generation_cache<chunk_generation_key, chunk, chunk_generation_key::hasher> m_chunk_builds;
    std::unordered_map<chunk_id, chunk, chunk_id::hasher>                                     m_chunks;
    std::unordered_map<terrain_edit_id, terrain_edit>                                         m_edits;
    std::unordered_map<chunk_id, std::vector<terrain_edit_id>, chunk_id::hasher>              m_edit_ids_by_root;
    terrain_edit_id                                                                           m_next_edit_id{1};
    uint64_t                                                                                  m_next_chunk_version{1};
    std::atomic<uint64_t>                                                                     m_data_revision{0};
    std::atomic<uint64_t>                                                                     m_edit_revision{0};
    bool                                                                                      m_replica{};
    std::vector<authoritative_region>                                                         m_regions;
    std::unordered_map<chunk_id, std::vector<size_t>, chunk_id::hasher>                       m_regions_by_root;
    std::unordered_map<chunk_id, std::shared_ptr<const baked_chunk>, chunk_id::hasher>        m_baked;
    std::vector<terrain_box>                                                                  m_baked_boxes;
    std::optional<bake_job>                                                                   m_bake;
    uint64_t                                                                                  m_volumes_revision{};
    std::unordered_map<chunk_id, uint64_t, chunk_id::hasher>                                  m_received_revisions;
};

[[nodiscard]] inline auto chunk_aabb_overlaps(chunk_id a, chunk_id b) noexcept -> bool {
    const glm::dvec3 a_min = chunk_origin_in_meters(a);
    const glm::dvec3 a_max = a_min + glm::dvec3(chunk_span_in_meters(a.lod));
    const glm::dvec3 b_min = chunk_origin_in_meters(b);
    const glm::dvec3 b_max = b_min + glm::dvec3(chunk_span_in_meters(b.lod));
    return a_min.x < b_max.x && b_min.x < a_max.x &&
           a_min.y < b_max.y && b_min.y < a_max.y &&
           a_min.z < b_max.z && b_min.z < a_max.z;
}

[[nodiscard]] auto chunk_ids_in_range(glm::dvec3 position, int lod, int margin_chunks)
    -> std::vector<chunk_id>;

// Chebyshev distance produces axis-aligned cubic LOD bands. With a Euclidean radius, two
// independently one-level transitions can meet diagonally and leave corner-touching chunks two
// LODs apart; cubic bands keep the transition planes aligned across faces, edges, and corners.
[[nodiscard]] inline auto cubic_distance_point_to_chunk_aabb(glm::dvec3 point, chunk_id id) noexcept -> double {
    const glm::dvec3 box_min = chunk_origin_in_meters(id);
    const glm::dvec3 box_max = box_min + glm::dvec3(chunk_span_in_meters(id.lod));
    const glm::dvec3 clamped{std::clamp(point.x, box_min.x, box_max.x),
                             std::clamp(point.y, box_min.y, box_max.y),
                             std::clamp(point.z, box_min.z, box_max.z)};
    return std::max({std::abs(point.x - clamped.x),
                     std::abs(point.y - clamped.y),
                     std::abs(point.z - clamped.z)});
}

using poi_id                                        = uint64_t;
using interest_id                                   = uint64_t; // zero is unregistered; ids are never reused
inline constexpr int         k_poi_lod_split_chunks = 1;
[[nodiscard]] constexpr auto lod_split_distance_in_meters(int lod) noexcept -> double {
    return k_poi_lod_split_chunks * chunk_span_in_meters(lod);
}
// Split boundaries (max-norm distance to a chunk box against whole chunk spans) and root
// neighbourhood edges all lie on this grid, so a POI selects the same chunks anywhere inside one
// cell, short of exactly on a boundary.
inline constexpr double   k_poi_selection_cell = chunk_span_in_meters(1);
[[nodiscard]] inline auto poi_selection_cell(glm::dvec3 position) noexcept -> glm::dvec3 {
    return glm::floor(position / k_poi_selection_cell);
}

// Root neighborhood around the POI, including POIs on negative boundaries.
[[nodiscard]] auto interest_roots(glm::dvec3 position) -> std::vector<chunk_id>;

inline auto select_octree_lod(chunk_id                                                node,
                              glm::dvec3                                              poi_position,
                              std::unordered_map<chunk_id, double, chunk_id::hasher>& desired) -> void {
    const double distance = cubic_distance_point_to_chunk_aabb(poi_position, node);
    if (node.lod > 0 && distance <= lod_split_distance_in_meters(node.lod)) {
        for (const chunk_id& child : node.get_childs())
            select_octree_lod(child, poi_position, desired);
        return;
    }
    const auto [it, inserted] = desired.try_emplace(node, distance);
    if (!inserted)
        it->second = std::min(it->second, distance);
}

class world_partition {
public:
    // Each consumer gets its own non-overlapping data cover. Simulation interests and client
    // interests share generation, but one client's camera must not change another's visual LODs.
    class interest_view {
    public:
        [[nodiscard]] auto desired_chunks() const noexcept -> const chunk_distance_map& { return m_desired; }
        [[nodiscard]] auto data_ready_chunks() const noexcept -> const chunk_distance_map& { return m_data_ready; }
        [[nodiscard]] auto revision() const noexcept -> uint64_t { return m_revision; }
        [[nodiscard]] auto selection_revision() const noexcept -> uint64_t { return m_selection_revision; }

    private:
        friend class world_partition;
        std::unordered_map<poi_id, glm::dvec3> m_pois;
        chunk_distance_map                     m_desired;
        chunk_distance_map                     m_requested;
        chunk_distance_map                     m_data_ready;
        std::vector<chunk_id>                  m_roots;
        uint64_t                               m_revision{0};
        uint64_t                               m_selection_revision{0};
        bool                                   m_selection_dirty{true};
    };

    [[nodiscard]] auto register_interest() -> interest_id {
        const interest_id id = m_next_interest_id++;
        m_interests.try_emplace(id);
        m_requests_dirty = true;
        return id;
    }

    auto remove_interest(interest_id id) -> void {
        if (m_interests.erase(id) != 0)
            m_requests_dirty = true;
    }

    // Moving within a selection cell keeps the selection; only the request distances go stale.
    auto set_poi(interest_id interest, poi_id id, glm::dvec3 position) -> void {
        auto& view                 = m_interests.at(interest);
        const auto [found, wz_new] = view.m_pois.try_emplace(id, position);
        if (!wz_new) {
            const bool wz_same_cell = poi_selection_cell(found->second) == poi_selection_cell(position);
            found->second           = position;
            if (wz_same_cell)
                return;
        }
        view.m_selection_dirty = true;
        m_requests_dirty       = true;
    }

    auto remove_poi(interest_id interest, poi_id id) -> void {
        auto& view = m_interests.at(interest);
        if (view.m_pois.erase(id) != 0) {
            view.m_selection_dirty = true;
            m_requests_dirty       = true;
        }
    }

    [[nodiscard]] auto find_interest(interest_id id) const noexcept -> const interest_view* {
        const auto found = m_interests.find(id);
        return found == m_interests.end() ? nullptr : &found->second;
    }

    // The union is generation demand, not a visual cover: different consumers may request
    // overlapping LODs. Every chunk id is admitted once, at its nearest requested distance.
    [[nodiscard]] auto requested_chunks() const noexcept -> const chunk_distance_map& { return m_requested; }
    [[nodiscard]] auto request_revision() const noexcept -> uint64_t { return m_request_revision; }

    // Called once per application iteration, after fixed ticks. Only changed interests rebuild
    // their selections. Completions and edits wake admission independently of camera movement.
    // Register/update/remove interests and call update on the owning game thread only; workers
    // touch only the generation bookkeeping below and world's synchronized cache.
    auto update(world& target_world, thread_pool& workers) -> void;
    auto close() noexcept -> void { m_jobs.cancel_and_wait(); }
    auto attach_jobs(task_group& session) -> void { m_jobs.attach_to(session); }

private:
    enum class generation_job_phase : uint8_t {
        queued,
        running,
    };

    struct generation_job_state {
        uint64_t             ticket;
        generation_job_phase phase{generation_job_phase::queued};
    };

    std::unordered_map<interest_id, interest_view> m_interests;
    interest_id                                    m_next_interest_id{1};
    bool                                           m_requests_dirty{true};
    chunk_distance_map                             m_requested;
    uint64_t                                       m_request_revision{};
    std::vector<std::pair<chunk_id, double>>       m_ordered_requests;
    std::vector<std::pair<chunk_id, double>>       m_generation_candidates;
    std::vector<chunk_id>                          m_ordered_roots;
    uint64_t                                       m_seen_data_revision{0};
    uint64_t                                       m_seen_edit_revision{0};
    uint64_t                                       m_seen_completion_revision{0};
    std::atomic<uint64_t>                          m_completion_revision{0};

    std::mutex                                                           m_generation_lock;
    std::unordered_map<chunk_id, generation_job_state, chunk_id::hasher> m_generation_in_flight;
    std::unordered_map<chunk_id, generation_job_state, chunk_id::hasher> m_root_generation_in_flight;
    chunk_id_set                                                         m_requested_for_generation;
    chunk_id_set                                                         m_requested_roots_for_generation;
    uint64_t                                                             m_next_generation_ticket{1};
    task_group                                                           m_jobs;
};

enum class open_space_result : uint8_t { open,
                                         closed };
[[nodiscard]] auto sample_open_space(world&     target_world,
                                     glm::dvec3 world_position,
                                     double     radius) -> open_space_result;


} // namespace terrain_system
