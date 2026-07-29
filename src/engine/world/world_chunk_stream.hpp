#pragma once

#include "engine/graphics/cpu/mesh.hpp"
#include "engine/graphics/render_common.hpp"
#include "engine/world/world_chunk.hpp"

#include <cstdint>
#include <mutex>
#include <optional>

#include <glm/ext/vector_float3.hpp>

class renderer;
class thread_pool;

// The first real consumer of async_upload_ticket/render_asset_state (render_common.hpp) — before
// this, both existed only as inert scaffolding that a blocking upload jumped straight past to
// `ready`. Generation runs on a shared thread_pool (passed into request() explicitly, not owned
// here — see thread_pool's own lifetime-ordering note) rather than a dedicated thread per instance:
// with a 3D terrain grid, the number of these can run into the hundreds, and a hundred-plus OS
// threads mostly sitting idle waiting on one chunk each isn't worth it. Generating any one LOD is a
// single, independent call (no coarser-level dependency, see world_chunk::generate's own comment).
//
// Mesh *extraction* (extract_surface_nets_mesh) also runs entirely on the pool worker, alongside
// generation — not on the main thread in poll(), where it used to live. Measured cost: extraction
// is the dominant cost by far (tens to ~900ms per chunk for a busy LOD0 tile, vs. ~1ms for the
// actual GPU upload) — it's pure CPU work over already-generated, immutable chunk data, with no
// dependency on the renderer, so there was never a reason for it to block the main thread the way
// the GPU upload genuinely has to. poll() now only does that upload, which is what actually needs
// to happen there.
//
// Only ever tracks one "desired" target (LOD + world-space origin) at a time (matching
// world_chunk's own whole-chunk-residency model) — a newer request simply supersedes whatever was
// last asked for; if a pool worker is still working on the superseded target when it finishes, that
// result is quietly dropped (see request()/generate_task()) rather than published. This is "terrain
// loading/generating requested by gameplay" (docs/main.md) — game_state.cpp calls
// request()/poll() explicitly, generation is never implicit. One instance covers one grid slot —
// game_state.hpp's terrain_slots holds one per tile of the terrain grid.
class world_chunk_stream {
public:
    world_chunk_stream()  = default;
    ~world_chunk_stream() = default;

    world_chunk_stream(const world_chunk_stream&)                    = delete;
    auto operator=(const world_chunk_stream&) -> world_chunk_stream& = delete;
    world_chunk_stream(world_chunk_stream&&)                         = delete;
    auto operator=(world_chunk_stream&&) -> world_chunk_stream&      = delete;

    // Requests generation of `lod` anchored at `world_origin`, submitting a task to `pool` only if
    // this differs from whatever was most recently requested (repeated requests of an unchanged
    // target are free — no new task, same ticket back). `color_by_lod` is captured now (not at
    // poll() time) since it decides how the pool task extracts the mesh — use recolor() to change
    // it for an already-generated chunk without a fresh generation. A request for a different
    // target supersedes the current one (see class comment) — `pool` must outlive this object (see
    // thread_pool's own lifetime note; game_state guarantees this via member declaration order).
    auto request(thread_pool& pool, world_chunk_lod lod, glm::vec3 world_origin, bool color_by_lod) -> async_upload_ticket;

    auto ticket_state(async_upload_ticket ticket) const noexcept -> render_asset_state;

    // What poll() actually finished uploading — enough for the caller (game_state.cpp) to build
    // and register its own rendered_object_primary/game_object; this class has no opinion on
    // scene/object-registry types, only on generating data and getting its mesh onto the GPU. No
    // material handle here deliberately: every terrain chunk at every LOD shares the exact same
    // material (a neutral white/dielectric carrier — the actual per-material look comes from
    // world_chunk_mesh.cpp's per-vertex color), so the caller supplies that one shared handle
    // itself rather than this class uploading a fresh, identical material per chunk (see this
    // class's own history if touched again: that was a real, measured source of per-chunk GPU
    // upload cost for a texture that never varies).
    struct completed_upload {
        handle_mesh_asset mesh;
        world_chunk_lod   lod;
    };

    // Call once per rendered frame, main thread only — this is where the GPU upload (the one part
    // of this pipeline that isn't safe off-thread) actually happens; extraction has already
    // finished on a pool worker by the time a result shows up here (see class comment). Returns a
    // value the one frame a result finishes uploading, std::nullopt every other frame.
    auto poll(renderer& engine) -> std::optional<completed_upload>;

    // Submits a background re-extraction of the last successfully generated chunk (see
    // m_last_chunk) with a different color_by_lod than it was last extracted (or generated) with.
    // Cheap to *call* every frame while a debug-color toggle is pending, same as request() — a
    // repeat call for a `color_by_lod` that's already been requested (whether via request() or a
    // prior recolor()) and not yet superseded is a no-op, so the caller doesn't need its own
    // "have I already asked for this" bookkeeping. Asynchronous, like request(): the result arrives
    // through poll() same as any other completed extraction, rather than being returned here
    // directly — re-extraction is exactly as expensive as the original (see class comment), so it
    // gets the same off-main-thread treatment. No-op if nothing has finished generating yet.
    auto recolor(thread_pool& pool, bool color_by_lod) -> void;

private:
    // The (LOD, world-space origin) pair identifying what this stream should currently be showing
    // — equality here is what request()/generate_task() use to decide "is this actually new work"
    // and "is this result still wanted".
    struct target {
        world_chunk_lod lod{world_chunk_lod::lod1};
        glm::vec3        world_origin{0.0f};

        friend auto operator==(const target&, const target&) -> bool = default;
    };

    // Runs on a thread_pool worker: generates `requested`, extracts its mesh, and — if it's still
    // what's wanted (a newer request() may have superseded it while this was running) — publishes
    // both the mesh (for poll() to upload) and the raw chunk (for a future recolor() to re-extract
    // from).
    auto generate_task(target requested, std::uint64_t ticket, bool color_by_lod) -> void;

    // Runs on a thread_pool worker: re-extracts m_last_chunk with `color_by_lod` and publishes it
    // exactly like generate_task, unless `expected` no longer matches m_desired (superseded by a
    // fresh request() in the meantime) or there's nothing to recolor.
    auto recolor_task(target expected, std::uint64_t ticket, bool color_by_lod) -> void;

    mutable std::mutex m_mutex;

    // The single current target, not a queue — a newer request() simply overwrites this before
    // submitting a new task; there's no wait-predicate/busy-loop concern here the way the old
    // dedicated-thread version had, since a task is only ever submitted when this actually changes.
    std::optional<target> m_desired;
    // What color_by_lod value request()/recolor() most recently submitted a task for, alongside
    // m_desired — lets recolor() dedupe exactly like request() does (repeat calls for a value
    // that's already in flight/published are free), rather than resubmitting a duplicate expensive
    // re-extraction every frame a toggle stays pending. Reset implicitly whenever request() picks a
    // new target, since a fresh generation always starts by extracting with whatever color_by_lod
    // it was given.
    bool m_requested_color_by_lod{false};

    // Set by generate_task()/recolor_task() once a result for m_desired's target finishes; cleared
    // once poll() picks it up. m_completed_lod travels alongside since poll() no longer has a
    // world_chunk on hand to read .lod from — just the already-extracted mesh.
    std::optional<cpu_mesh> m_completed_mesh;
    world_chunk_lod          m_completed_lod{world_chunk_lod::lod1};
    std::uint64_t            m_completed_ticket{0};

    std::uint64_t      m_next_ticket{1};
    std::uint64_t      m_latest_ticket{0};
    render_asset_state m_latest_state{render_asset_state::missing};

    // The last chunk generate_task() successfully generated — retained (not just discarded after
    // extraction) so recolor_task() can re-extract without asking the pool to regenerate data that
    // hasn't changed.
    std::optional<world_chunk> m_last_chunk;
};
