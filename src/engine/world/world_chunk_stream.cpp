#include "engine/world/world_chunk_stream.hpp"
#include "engine/graphics/graphics_asset_manager.hpp"
#include "engine/world/world_chunk_mesh.hpp"

world_chunk_stream::world_chunk_stream()
    : m_worker([this](std::stop_token stop_token) { worker_loop(stop_token); }) {}

world_chunk_stream::~world_chunk_stream() {
    m_worker.request_stop();
    m_cv.notify_all();
    // ~std::jthread joins automatically once worker_loop observes the stop request.
}

auto world_chunk_stream::request(world_chunk_lod lod, glm::vec3 world_origin) -> async_upload_ticket {
    std::lock_guard lock(m_mutex);
    const target     requested{.lod = lod, .world_origin = world_origin};
    if (m_desired != requested) {
        m_desired       = requested;
        m_latest_ticket = m_next_ticket++;
        m_latest_state  = render_asset_state::queued;
        m_cv.notify_one();
    }
    return async_upload_ticket{m_latest_ticket};
}

auto world_chunk_stream::ticket_state(async_upload_ticket ticket) const noexcept -> render_asset_state {
    std::lock_guard lock(m_mutex);
    if (ticket.value != m_latest_ticket)
        return render_asset_state::missing; // a stale ticket from a since-superseded request
    return m_latest_state;
}

auto world_chunk_stream::worker_loop(std::stop_token stop_token) -> void {
    while (true) {
        target target_value{};
        {
            std::unique_lock lock(m_mutex);
            const bool wz_woke_for_work =
                m_cv.wait(lock, stop_token, [this] { return m_desired.has_value() && m_desired != m_last_started; });
            if (!wz_woke_for_work)
                return; // stop requested (and no distinct new work waiting)
            target_value   = *m_desired;
            m_last_started = target_value;
        }

        // Coarse-to-fine chain: lod2 is always generated first (cheapest, no dependency), lod1
        // samples it plus one more noise octave, lod0 samples lod1 the same way — see
        // world_chunk::generate's own comment. Intermediate coarser levels are local temporaries;
        // nothing caches them between requests (generating one level is cheap enough that the
        // lifetime bookkeeping a cache would need isn't worth it yet). All 3 share the same
        // world_origin — only the sampling resolution changes along the chain.
        world_chunk lod2_chunk;
        lod2_chunk.generate(world_chunk_lod::lod2, nullptr, 1, target_value.world_origin);

        world_chunk result;
        if (target_value.lod == world_chunk_lod::lod2) {
            result = std::move(lod2_chunk);
        } else {
            world_chunk lod1_chunk;
            lod1_chunk.generate(world_chunk_lod::lod1, &lod2_chunk, 2, target_value.world_origin);
            if (target_value.lod == world_chunk_lod::lod1)
                result = std::move(lod1_chunk);
            else
                result.generate(world_chunk_lod::lod0, &lod1_chunk, 3, target_value.world_origin);
        }

        {
            std::lock_guard lock(m_mutex);
            // A newer request may have superseded target_value while this was generating — drop
            // this result in that case, the next loop iteration picks up the new target instead.
            if (m_desired == target_value) {
                m_completed_chunk  = std::move(result);
                m_completed_ticket = m_latest_ticket;
            }
        }
    }
}

auto world_chunk_stream::poll(renderer& engine, bool color_by_lod) -> std::optional<completed_upload> {
    std::optional<world_chunk> finished_chunk;
    std::uint64_t              finished_ticket = 0;
    {
        std::lock_guard lock(m_mutex);
        if (!m_completed_chunk)
            return std::nullopt;
        finished_chunk  = std::move(m_completed_chunk);
        finished_ticket = m_completed_ticket;
        m_completed_chunk.reset();
        if (finished_ticket == m_latest_ticket)
            m_latest_state = render_asset_state::uploading;
    }
    if (finished_ticket != m_latest_ticket)
        return std::nullopt; // superseded again since the worker published it — drop it

    const world_chunk_lod finished_lod = finished_chunk->lod;
    const cpu_mesh         terrain_mesh = extract_surface_nets_mesh(*finished_chunk, color_by_lod);

    {
        std::lock_guard lock(m_mutex);
        m_last_chunk = std::move(finished_chunk);
    }

    if (terrain_mesh.vertices().vertex_count() == 0) {
        std::lock_guard lock(m_mutex);
        if (finished_ticket == m_latest_ticket)
            m_latest_state = render_asset_state::ready; // ready, just nothing to show — a valid outcome for an all-air/all-solid chunk
        return std::nullopt;
    }

    // Neutral white + fully dielectric/rough: the real per-material (or per-LOD debug) look comes
    // from world_chunk_mesh.cpp's per-vertex color, which the shader multiplies into base_color —
    // a tinted factor here would double-tint on top of that instead of just scaling
    // roughness/metallic.
    graphics_asset_manager      assets(engine);
    const handle_mesh_asset           mesh_handle     = assets.upload_mesh(terrain_mesh);
    const handle_primary_pbr_material material_handle = assets.upload_solid_material({1.0f, 1.0f, 1.0f, 1.0f}, 0.0f, 0.9f);

    {
        std::lock_guard lock(m_mutex);
        if (finished_ticket == m_latest_ticket)
            m_latest_state = render_asset_state::ready;
    }

    return completed_upload{.mesh = mesh_handle, .material = material_handle, .lod = finished_lod};
}

auto world_chunk_stream::recolor(renderer& engine, bool color_by_lod) -> std::optional<completed_upload> {
    std::optional<world_chunk> chunk_copy;
    {
        std::lock_guard lock(m_mutex);
        if (!m_last_chunk)
            return std::nullopt;
        chunk_copy = m_last_chunk; // world_chunk is copyable (plain data), unlike world_chunk_stream itself
    }

    const world_chunk_lod chunk_lod    = chunk_copy->lod;
    const cpu_mesh          terrain_mesh = extract_surface_nets_mesh(*chunk_copy, color_by_lod);
    if (terrain_mesh.vertices().vertex_count() == 0)
        return std::nullopt;

    graphics_asset_manager      assets(engine);
    const handle_mesh_asset           mesh_handle     = assets.upload_mesh(terrain_mesh);
    const handle_primary_pbr_material material_handle = assets.upload_solid_material({1.0f, 1.0f, 1.0f, 1.0f}, 0.0f, 0.9f);

    return completed_upload{.mesh = mesh_handle, .material = material_handle, .lod = chunk_lod};
}
