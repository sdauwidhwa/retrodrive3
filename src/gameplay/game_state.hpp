#pragma once

#include "core/deterministic_generation_cache.hpp"
#include "graphics/render_scene.hpp"
#include "physics/physics_world.hpp"
#include "scene/game_object.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <vector>

class thread_pool;

namespace terrain_system {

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

using terrain_edit_id = uint64_t;

enum class terraform_operation : uint8_t {
    add_solid,
    remove_solid,
};

// Terraforming is stored as sparse, deterministic CSG commands rather than baked into generated
// chunks. Generated chunks are disposable caches; these commands are the only state that a save
// file eventually needs to persist.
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

[[nodiscard]] auto generate_terrain_chunk(uint64_t                      seed,
                                          chunk_id                      id,
                                          std::span<const terrain_edit> edits,
                                          uint64_t                      source_revision) -> chunk;

class world {
public:
    explicit world(uint64_t seed = 0) noexcept
        : m_seed(seed) {}

    // The expensive build occurs outside m_lock. The returned chunk is a cheap immutable snapshot
    // (its surface payload is shared), so render workers never retain pointers into a live map.
    [[nodiscard]] auto get_or_create_chunk(chunk_id id) -> chunk;
    // Root topology is a prerequisite shared by every chunk inside one LOD15 root. Partition
    // workers prepare it as its own job so chunk workers never block waiting for another worker.
    auto               prepare_generation_root(chunk_id id) const -> void;
    [[nodiscard]] auto generation_root_is_ready(chunk_id id) const -> bool;
    [[nodiscard]] auto try_get_chunk(chunk_id id) const -> std::optional<chunk>;
    [[nodiscard]] auto chunk_is_current(chunk_id id) const -> bool;
    [[nodiscard]] auto revision() const -> uint64_t;
    [[nodiscard]] auto edit_revision() const -> uint64_t;

    [[nodiscard]] auto sample_signed_distance(glm::dvec3 world_position, int detail_lod = 0) const -> double;

    auto               terraform_sphere(glm::dvec3          center,
                                        double              radius,
                                        terraform_operation operation,
                                        uint8_t             material = 0) -> terrain_edit_id;
    [[nodiscard]] auto extract_sphere(glm::dvec3 center, double radius, uint32_t samples_per_axis = 24)
        -> terrain_extraction_result;
    auto remove_terrain_edit(terrain_edit_id id) -> bool;

private:
    struct generation_input {
        std::vector<terrain_edit> edits;
        uint64_t                  revision;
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

    [[nodiscard]] auto capture_generation_input_locked(chunk_id id) const -> generation_input;

    uint64_t                                                                                  m_seed;
    mutable std::mutex                                                                        m_lock;
    deterministic_generation_cache<chunk_generation_key, chunk, chunk_generation_key::hasher> m_chunk_builds;
    std::unordered_map<chunk_id, chunk, chunk_id::hasher>                                     m_chunks;
    std::unordered_map<terrain_edit_id, terrain_edit>                                         m_edits;
    std::unordered_map<chunk_id, std::vector<terrain_edit_id>, chunk_id::hasher>              m_edit_ids_by_root;
    terrain_edit_id                                                                           m_next_edit_id{1};
    uint64_t                                                                                  m_next_chunk_version{1};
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

using poi_id                                = uint64_t;
inline constexpr int k_poi_lod_split_chunks = 1;

inline auto select_octree_lod(chunk_id                                                node,
                              glm::dvec3                                              poi_position,
                              std::unordered_map<chunk_id, double, chunk_id::hasher>& desired) -> void {
    const double distance = cubic_distance_point_to_chunk_aabb(poi_position, node);
    if (node.lod > 0 && distance <= static_cast<double>(k_poi_lod_split_chunks) * chunk_span_in_meters(node.lod)) {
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
    auto set_poi(poi_id id, glm::dvec3 position) -> void {
        const chunk_id   containing_chunk = locate(position, 0).id;
        const glm::dvec3 centered_position =
            chunk_origin_in_meters(containing_chunk) + glm::dvec3{k_lod0_chunk_size_in_meters * 0.5};
        const auto found = m_pois.find(id);
        if (found != m_pois.end() && found->second == centered_position)
            return;
        m_pois[id]   = centered_position;
        m_pois_dirty = true;
    }
    auto remove_poi(poi_id id) -> void {
        m_pois_dirty |= m_pois.erase(id) != 0;
    }
    [[nodiscard]] auto pois() const noexcept -> const std::unordered_map<poi_id, glm::dvec3>& { return m_pois; }

    // Computes the logical leaf set, its small ancestor fallback closure, and submits a bounded
    // number of independent chunk builds. Proximity drives the nearest branch toward fine LOD,
    // with parents ordered before children at equal distance. Moving a POI preserves still-relevant
    // queued work.
    auto update(world& target_world, thread_pool& workers) -> void;

    [[nodiscard]] auto desired_chunks() const noexcept
        -> const std::unordered_map<chunk_id, double, chunk_id::hasher>& { return m_desired; }

    // Gap-free best-ready cover: a parent remains visible until every requested child subtree has
    // a ready replacement. Renderer state follows this set, not the eventual leaf set above.
    [[nodiscard]] auto render_chunks() const noexcept
        -> const std::unordered_map<chunk_id, double, chunk_id::hasher>& { return m_render; }
    [[nodiscard]] auto render_revision() const noexcept -> uint64_t { return m_render_revision; }

private:
    enum class generation_job_phase : uint8_t {
        queued,
        running,
    };

    struct generation_job_state {
        uint64_t             ticket;
        generation_job_phase phase{generation_job_phase::queued};
    };

    std::unordered_map<poi_id, glm::dvec3>                 m_pois;
    std::unordered_map<chunk_id, double, chunk_id::hasher> m_desired;
    std::unordered_map<chunk_id, double, chunk_id::hasher> m_requested;
    std::unordered_map<chunk_id, double, chunk_id::hasher> m_render;
    std::vector<chunk_id>                                  m_roots;
    std::vector<std::pair<chunk_id, double>>               m_ordered_requested;
    // The ready-cover revision tracks topology, not distance-only priority changes.
    uint64_t                                               m_last_world_revision{};
    uint64_t                                               m_last_edit_revision{};
    uint64_t                                               m_render_revision{1};
    bool                                                   m_pois_dirty{true};
    bool                                                   m_generation_scan_complete{};

    std::mutex                                                           m_generation_lock;
    std::unordered_map<chunk_id, generation_job_state, chunk_id::hasher> m_generation_in_flight;
    std::unordered_map<chunk_id, generation_job_state, chunk_id::hasher> m_root_generation_in_flight;
    std::unordered_set<chunk_id, chunk_id::hasher>                       m_requested_for_generation;
    std::unordered_set<chunk_id, chunk_id::hasher>                       m_requested_roots_for_generation;
    uint64_t                                                             m_next_generation_ticket{1};
};

enum class open_space_result : uint8_t { open,
                                         closed };
[[nodiscard]] auto sample_open_space(world&     target_world,
                                     glm::dvec3 world_position,
                                     double     radius) -> open_space_result;

auto run_debug_self_check(uint64_t seed) -> void;

} // namespace terrain_system

class renderer;
class rendered_window;
class dom_tree;
class dom_render;
struct client_state;
class terrain_render_manager;

enum class camera_mode : std::uint8_t { fixed,
                                        spectator };

struct camera_policy {
    camera_mode mode{camera_mode::spectator};
};

struct game_state {
    explicit game_state(std::uint64_t world_seed = 0) noexcept
        : terrain_world(world_seed) {}

    game_object_registry            object_registry;
    camera_policy                   camera;
    terrain_system::world           terrain_world;
    terrain_system::world_partition terrain_interest;

    auto request_physics() -> physics_world& {
        if (!m_physics) {
            m_physics = std::make_unique<physics_world>();
            m_physics->initialize();
        }
        return *m_physics;
    }

    auto has_physics() const noexcept -> bool { return static_cast<bool>(m_physics); }

private:
    std::unique_ptr<physics_world> m_physics;
};

auto gameplay_tick(game_state&  state,
                   float        fixed_dt,
                   glm::dvec3   poi_position,
                   thread_pool& workers) -> void;

auto render_tick(game_state&             state,
                 const client_state&     client,
                 render_scene&           scene,
                 renderer&               engine,
                 rendered_window&        window,
                 terrain_render_manager& terrain_renderer,
                 thread_pool&            workers,
                 float                   alpha,
                 const dom_tree&         ui_tree,
                 const dom_render&       ui_renderer) -> void;
