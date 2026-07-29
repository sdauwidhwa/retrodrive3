#pragma once

#include "engine/graphics/render_common.hpp"
#include "engine/world/world_chunk.hpp"

#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <optional>
#include <thread>

#include <glm/ext/vector_float3.hpp>

class renderer;

// The first real consumer of async_upload_ticket/render_asset_state (render_common.hpp) — before
// this, both existed only as inert scaffolding that a blocking upload jumped straight past to
// `ready`. Owns a single dedicated background thread (not a general job pool — nothing here needs
// more than one generation in flight at a time) that runs world_chunk::generate's coarse-to-fine
// chain (lod2 -> lod1 -> lod0 as needed) off the main thread. Intermediate coarser levels are
// regenerated on demand rather than cached — generating one level (64^3 samples, a handful of
// octaves each) is cheap enough that caching them isn't worth the lifetime bookkeeping yet.
//
// Only ever tracks one "desired" target (LOD + world-space origin) at a time (matching
// world_chunk's own whole-chunk-residency model) — a newer request simply supersedes whatever the
// worker was about to start next, this never queues multiple distinct chunks. This is "terrain
// loading/generating requested by gameplay" (docs/main.md) — game_state.cpp calls
// request()/poll() explicitly, generation is never implicit. One instance covers one grid slot —
// game_state.hpp's terrain_slots holds one per tile of the terrain grid.
class world_chunk_stream {
public:
    world_chunk_stream();
    ~world_chunk_stream();

    world_chunk_stream(const world_chunk_stream&)                    = delete;
    auto operator=(const world_chunk_stream&) -> world_chunk_stream& = delete;
    world_chunk_stream(world_chunk_stream&&)                         = delete;
    auto operator=(world_chunk_stream&&) -> world_chunk_stream&      = delete;

    // Requests generation of `lod` anchored at `world_origin`. Returns the same ticket for
    // repeated requests of whatever target is already current (in flight or the most recently
    // completed one) — callers don't need their own de-duplication. A request for a different
    // target supersedes the current one (see class comment) — the worker notices next time it
    // checks, even mid-generation.
    auto request(world_chunk_lod lod, glm::vec3 world_origin) -> async_upload_ticket;

    auto ticket_state(async_upload_ticket ticket) const noexcept -> render_asset_state;

    // What poll()/recolor() actually finished uploading — enough for the caller (game_state.cpp)
    // to build and register its own rendered_object_primary/game_object; this class has no
    // opinion on scene/object-registry types, only on generating data and getting its mesh onto
    // the GPU.
    struct completed_upload {
        handle_mesh_asset           mesh;
        handle_primary_pbr_material material;
        world_chunk_lod             lod;
    };

    // Call once per rendered frame, main thread only (this is where the GPU upload — the one part
    // of this pipeline that isn't safe off-thread — actually happens). `color_by_lod` selects
    // which coloring a freshly-finished chunk's mesh gets extracted with (see
    // world_chunk_mesh.hpp). Returns a value the one frame a generation finishes and gets
    // uploaded, std::nullopt every other frame.
    auto poll(renderer& engine, bool color_by_lod) -> std::optional<completed_upload>;

    // Re-extracts + re-uploads the last successfully generated chunk (see m_last_chunk) with a
    // different color_by_lod than it was last extracted with — no generation involved, so this is
    // cheap and safe to call every time a debug-color toggle flips, not just on a genuine LOD
    // change. std::nullopt if nothing has completed generation yet.
    auto recolor(renderer& engine, bool color_by_lod) -> std::optional<completed_upload>;

private:
    auto worker_loop(std::stop_token stop_token) -> void;

    // The (LOD, world-space origin) pair identifying what this stream should currently be showing
    // — equality here is what request()/the worker use to decide "is this actually new work".
    struct target {
        world_chunk_lod lod{world_chunk_lod::lod1};
        glm::vec3        world_origin{0.0f};

        friend auto operator==(const target&, const target&) -> bool = default;
    };

    mutable std::mutex          m_mutex;
    std::condition_variable_any m_cv;

    // Inbox (main thread writes, worker reads) — the single current target, not a queue.
    std::optional<target> m_desired;
    // Worker-owned (only ever read/written from worker_loop, but guarded by m_mutex since it's
    // read inside the same predicate that reads m_desired): the last target the worker actually
    // started generating. The wait predicate requires m_desired to differ from this — without it,
    // m_desired.has_value() alone stays true forever after the first request, so wait() never
    // actually blocks again: the worker busy-loops regenerating the same chunk as fast as it can
    // (constant stutter from the repeated extraction+upload this triggers every frame in poll()),
    // and — because wait(lock, stoken, pred) falls through to `return pred()` once
    // stop_requested() is true, independent of the stop request — it also never observes a stop
    // request, hanging the process on exit. Both symptoms, one root cause; see this session's
    // history if this code is touched again.
    std::optional<target> m_last_started;

    // Outbox (worker writes, main thread reads via poll()) — set once generation of
    // m_desired_ticket's target finishes; cleared once poll() picks it up.
    std::optional<world_chunk> m_completed_chunk;
    std::uint64_t              m_completed_ticket{0};

    std::uint64_t      m_next_ticket{1};
    std::uint64_t      m_latest_ticket{0};
    render_asset_state m_latest_state{render_asset_state::missing};

    // The last chunk poll() successfully uploaded — retained (not just discarded after upload) so
    // recolor() can re-extract without asking the worker to regenerate data that hasn't changed.
    std::optional<world_chunk> m_last_chunk;

    // Declared last: must start running only after every member above is constructed, since the
    // worker thread body reads/writes them from its very first iteration.
    std::jthread m_worker;
};
