#pragma once


#include "graphics/render_scene.hpp"
#include "physics/physics_world.hpp"
#include "scene/game_object.hpp"

#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>



namespace terrain_system {

constexpr size_t k_chunk_size_in_cells = 32;
constexpr double k_cell_size_in_meters = 0.25;

struct chunk_id {
    int lod;

    // coords are always absolute world coord and does not scale with lod
    // valid lod1 coord is x=0, x=2 or x=4
    int64_t z;
    int64_t y;
    int64_t x;

    constexpr auto operator==(const chunk_id&) const noexcept -> bool = default;

    [[nodiscard]] constexpr auto operator+(const chunk_id& other) const noexcept -> chunk_id {
        return {
            .lod = lod,
            .z   = z + other.z,
            .y   = y + other.y,
            .x   = x + other.x};
    }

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

            if constexpr (sizeof(size_t) < sizeof(uint64_t)) {
                hash ^= hash >> 32;
            }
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

    constexpr auto operator[](const chunk_id& coord) noexcept -> TCell& {
        return data[coord.z][coord.y][coord.x];
    }

    constexpr auto operator[](const chunk_id& coord) const noexcept -> const TCell& {
        return data[coord.z][coord.y][coord.x];
    }
};

template <size_t k_size>
struct array3d_bit {
    static constexpr size_t k_cell_count = k_size * k_size * k_size;

    std::bitset<k_cell_count> data;

    constexpr auto operator[](const chunk_id& coord) noexcept -> typename std::bitset<k_cell_count>::reference {
        return data[index(coord)];
    }

    constexpr auto operator[](const chunk_id& coord) const noexcept -> bool {
        return data[index(coord)];
    }

private:
    [[nodiscard]] static constexpr auto index(const chunk_id& coord) noexcept -> size_t {
        return (static_cast<size_t>(coord.z) * k_size + static_cast<size_t>(coord.y)) * k_size + static_cast<size_t>(coord.x);
    }
};





struct lod15_meta_list_junction {
    std::vector<glm::vec<3, double>> junction_centers;

    auto generate() -> lod15_meta_list_junction {
        
    }
};

struct lod15_meta_list_links {
    // contains all links, including those crossing chunk borders
    // does not contains links that randomness decided not to spawn
    // randomness by hash of junctions
    std::vector<std::array<glm::vec<3, double>, 2>> links;
};

struct lod15_meta_gen {
    array3d<uint8_t, k_chunk_size_in_cells> density_factor;
};


// 27x lod15_meta_list_junction                             -> lod15_meta_list_links
// 27x lod15_meta_list_junction + 27x lod15_meta_list_links -> LOD15 gen meta
// LOD15 gen meta -> LOD12 gen meta -> ... -> LOD3 gen meta -> LOD0 canonical


struct chunk {
    // used for canonical LOD0 and derived LOD1~15
    array3d<uint8_t, k_chunk_size_in_cells> m_density;
};

struct root_chunk_area {
    std::mutex m_lock;

    std::unordered_map<chunk_id, chunk, chunk_id::hasher> m_chunks[16];
    std::unordered_map<chunk_id, chunk, chunk_id::hasher> m_gen_meta[5];
};

// a dimension (like overworld, nether, end in Minecraft)
struct world {
    std::unordered_map<chunk_id, root_chunk_area, chunk_id::hasher> m_root_chunk_areas;
};




}




// Forward-declared rather than included in full: game_state.hpp only needs reference parameters
// to these, never a complete type as a member — keeps this header's compile-time coupling to
// rendering/UI/windowing down, matching this codebase's existing forward-declaration discipline
// (e.g. input_state.hpp's `struct GLFWwindow;`). game_state.cpp, which actually calls methods on
// them, includes the real headers.
class renderer;
class rendered_window;
class dom_tree;
class dom_render;
struct client_state;

// What camera behavior game_state currently allows — the policy half of the camera split (see
// docs/main.md's "## Multiplayer" section for the general principle this follows): game_state
// dictates what's allowed, client_state (gameplay/client_state.hpp) holds the actual
// navigated viewpoint. Only spectator is functional today (an unconstrained fly-around debug/dev
// camera, not tied to any game_object); fixed exists so future gameplay (piloting a ship, a
// cutscene) has a real lever to take navigation away from the client without game_state needing to
// know anything about how navigation itself works.
enum class camera_mode : std::uint8_t { fixed,
                                        spectator };

struct camera_policy {
    camera_mode mode{camera_mode::spectator};
};

// Everything a gameplay_tick reads/mutates. render_scene stays a separate top-level object in
// app.cpp's run() — it's the rendering-side bridge, not gameplay state itself.
//
struct game_state {
    game_object_registry object_registry;

    // What camera behavior is currently allowed — not a viewpoint itself, see camera_policy above.
    // The actual navigated camera lives in client_state, never here.
    camera_policy camera;

    // Not part of canonical/replicated game state. physics_world is a locally-owned, best-effort
    // deterministic realization that each running process (a future headless server, each client)
    // constructs and ticks independently from the same canonical inputs. game_state requests
    // its construction rather than owning it unconditionally, since not every game_state instance
    // needs local physics (e.g. one used only for menu/preview rendering). Cross-instance
    // synchronization (an authority pushing a correction into a dependent instance's physics) is
    // real future work this model must not preclude, but is not implemented now — consistent with
    // docs/main.md's Multiplayer section already treating wire protocol/authority as deferred.
    auto request_physics() -> physics_world& {
        if (!m_physics) {
            m_physics = std::make_unique<physics_world>();
            m_physics->initialize();
        }
        return *m_physics;
    }

    auto has_physics() const noexcept -> bool {
        return static_cast<bool>(m_physics);
    }

private:
    std::unique_ptr<physics_world> m_physics;
};

// Fixed-rate simulation step.
auto gameplay_tick(game_state& state, float fixed_dt) -> void;

// Runs once per rendered frame (variable rate) rather than once per gameplay tick (fixed rate):
// blends each object's transform toward its current gameplay-tick pose at fraction `alpha` of the
// tick still left in the caller's accumulator, submits the UI tree, then submits the 3D scene.
// Reads the camera from `client`, never from `state`.
auto render_tick(game_state&         state,
                 const client_state& client,
                 render_scene&       scene,
                 renderer&           engine,
                 rendered_window&    window,
                 float               alpha,
                 const dom_tree&     ui_tree,
                 const dom_render&   ui_renderer) -> void;
