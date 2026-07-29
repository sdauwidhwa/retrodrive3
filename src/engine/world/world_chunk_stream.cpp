#include "engine/world/world_chunk_stream.hpp"
#include "engine/core/thread_pool.hpp"
#include "engine/graphics/graphics_asset_manager.hpp"
#include "engine/perf/zone_marker.hpp"
#include "engine/world/world_chunk_mesh.hpp"
#include "engine/world/world_gen.hpp"

auto world_chunk_stream::request(thread_pool& pool, world_chunk_lod lod, glm::vec3 world_origin, bool color_by_lod) -> async_upload_ticket {
    std::lock_guard lock(m_mutex);
    const target     requested{.lod = lod, .world_origin = world_origin};
    if (m_desired != requested) {
        m_desired                = requested;
        m_requested_color_by_lod = color_by_lod;
        m_latest_ticket          = m_next_ticket++;
        m_latest_state           = render_asset_state::queued;
        const std::uint64_t ticket = m_latest_ticket;
        pool.submit([this, requested, ticket, color_by_lod] { generate_task(requested, ticket, color_by_lod); });
    }
    return async_upload_ticket{m_latest_ticket};
}

auto world_chunk_stream::ticket_state(async_upload_ticket ticket) const noexcept -> render_asset_state {
    std::lock_guard lock(m_mutex);
    if (ticket.value != m_latest_ticket)
        return render_asset_state::missing; // a stale ticket from a since-superseded request
    return m_latest_state;
}

auto world_chunk_stream::generate_task(target requested, std::uint64_t ticket, bool color_by_lod) -> void {
    // Every LOD is generated directly, in one call, with no coarser-level dependency — see
    // world_chunk::generate's own comment for why that's not just simpler but what actually makes
    // different LODs agree at their shared boundaries.
    world_chunk result;
    {
        perf_zone_cpu zone("world_chunk::generate");
        result.generate(requested.lod, k_world_seed, requested.world_origin);
    }

    // Extraction happens here too, off the main thread — see this class's own header comment for
    // why (measured as the dominant cost, not the GPU upload poll() still does).
    cpu_mesh mesh;
    {
        perf_zone_cpu zone("extract_surface_nets_mesh");
        mesh = extract_surface_nets_mesh(result, color_by_lod);
    }

    std::lock_guard lock(m_mutex);
    // A newer request() may have overwritten m_desired while this was running — drop this result
    // in that case, whichever task is working on the current target will publish instead.
    if (m_desired == requested) {
        m_last_chunk       = std::move(result);
        m_completed_mesh   = std::move(mesh);
        m_completed_lod    = requested.lod;
        m_completed_ticket = ticket;
    }
}

auto world_chunk_stream::recolor(thread_pool& pool, bool color_by_lod) -> void {
    std::lock_guard lock(m_mutex);
    if (!m_last_chunk || !m_desired || m_requested_color_by_lod == color_by_lod)
        return; // nothing to recolor, or this coloring is already in flight/published
    m_requested_color_by_lod = color_by_lod;
    const target         expected = *m_desired;
    const std::uint64_t   ticket   = m_latest_ticket;
    pool.submit([this, expected, ticket, color_by_lod] { recolor_task(expected, ticket, color_by_lod); });
}

auto world_chunk_stream::recolor_task(target expected, std::uint64_t ticket, bool color_by_lod) -> void {
    std::optional<world_chunk> chunk_copy;
    {
        std::lock_guard lock(m_mutex);
        if (m_desired != expected || !m_last_chunk)
            return; // superseded by a newer request(), or nothing left to recolor
        chunk_copy = m_last_chunk; // world_chunk is copyable (plain data), unlike world_chunk_stream itself
    }

    cpu_mesh mesh;
    {
        perf_zone_cpu zone("extract_surface_nets_mesh");
        mesh = extract_surface_nets_mesh(*chunk_copy, color_by_lod);
    }

    std::lock_guard lock(m_mutex);
    if (m_desired == expected) {
        m_completed_mesh   = std::move(mesh);
        m_completed_lod    = chunk_copy->lod;
        m_completed_ticket = ticket;
    }
}

auto world_chunk_stream::poll(renderer& engine) -> std::optional<completed_upload> {
    std::optional<cpu_mesh> finished_mesh;
    std::uint64_t            finished_ticket = 0;
    world_chunk_lod           finished_lod{};
    {
        std::lock_guard lock(m_mutex);
        if (!m_completed_mesh)
            return std::nullopt;
        finished_mesh   = std::move(m_completed_mesh);
        finished_ticket = m_completed_ticket;
        finished_lod    = m_completed_lod;
        m_completed_mesh.reset();
        if (finished_ticket == m_latest_ticket)
            m_latest_state = render_asset_state::uploading;
    }
    if (finished_ticket != m_latest_ticket)
        return std::nullopt; // superseded again since the worker published it — drop it

    if (finished_mesh->vertices().vertex_count() == 0) {
        std::lock_guard lock(m_mutex);
        if (finished_ticket == m_latest_ticket)
            m_latest_state = render_asset_state::ready; // ready, just nothing to show — a valid outcome for an all-air/all-solid chunk
        return std::nullopt;
    }

    // No material upload here — see completed_upload's own comment for why that's the caller's
    // job, once, rather than this class re-uploading an identical one per chunk. This is now the
    // only GPU-touching (and therefore main-thread-only) work poll() does — extraction already
    // happened on a pool worker.
    handle_mesh_asset mesh_handle;
    {
        perf_zone_cpu           zone("upload_terrain_mesh");
        graphics_asset_manager assets(engine);
        mesh_handle = assets.upload_mesh(*finished_mesh);
    }

    {
        std::lock_guard lock(m_mutex);
        if (finished_ticket == m_latest_ticket)
            m_latest_state = render_asset_state::ready;
    }

    return completed_upload{.mesh = mesh_handle, .lod = finished_lod};
}
