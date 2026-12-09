#pragma once

#include "graphics/vk_obj_raii.hpp"
#include "perf/context.hpp"




enum class gpu_zone_id : std::uint32_t {
    frame = 0,
    gbuffer,
    resolve,
    swapchain_pass,
    count,
};

// Vulkan-timestamp-query-backed GPU zone recorder: one VkQueryPool per frame-in-flight slot (each
// sized for every gpu_zone_id's begin+end pair), reset and written to from within
// renderer::record_commands(), and read back in renderer::draw_frame() at the exact point that
// slot's fence wait in begin_frame_uploads() already proves its last submission (which wrote these same timestamps,
// max_frames_in_flight frames ago) is complete — no new synchronization needed beyond what
// the renderer already does. Completed zones are pushed as zone_kind::gpu events into the
// calling thread's capture buffer, exported on separate GPU tracks. Query recording is disabled
// outside a global capture; session/frame ids prevent delayed results leaking into a later capture.
//
// Not fail-safe, same as the rest of the perf system: some (rare) devices don't support
// timestamps on the graphics queue at all (timestampValidBits == 0) — initialize() detects this
// and every other method silently no-ops for the rest of the run rather than throwing, since GPU
// timing is diagnostic-only, never load-bearing.
//
// v1 limitation: raw ticks convert to nanoseconds via timestampPeriod, but that's the GPU's own
// clock domain, not calibrated against the CPU's steady_clock (VK_EXT_calibrated_timestamps would
// be needed for true calibration — out of scope). readback() applies a one-point-per-frame
// approximation instead (rebasing so the frame zone's end lines up with "now" at readback time,
// since the fence wait just proved that's approximately when the GPU finished), which keeps GPU
// zones landing in the right neighborhood of a merged CPU+GPU trace rather than at an unrelated
// GPU-boot-relative timestamp, without claiming true cross-domain precision.
class gpu_zone_recorder {
public:
    auto initialize(VkPhysicalDevice physical_device, std::uint32_t queue_family, std::uint32_t frame_in_flight_count) -> void;

    // Must be called before destroying the VkDevice this recorder's query pools belong to (e.g.
    // from renderer::cleanup(), before device_context::reset_device()) — a query pool is a child
    // object of the device and must be destroyed first, same as every other Vulkan resource
    // renderer.hpp already explicitly tears down in that method.
    auto shutdown() noexcept -> void;

    // Resets this slot's query pool for reuse (each query must be reset before its first use, and
    // again between every reuse) and marks it as primed — see readback()'s own comment for why
    // that matters on a slot's very first use.
    auto reset(VkCommandBuffer command_buffer, std::uint32_t frame_in_flight_index) noexcept -> void;
    auto write_begin(VkCommandBuffer command_buffer, std::uint32_t frame_in_flight_index, gpu_zone_id zone) const noexcept -> void;
    auto write_end(VkCommandBuffer command_buffer, std::uint32_t frame_in_flight_index, gpu_zone_id zone) const noexcept -> void;

    // Reads back whichever zones were written last time this frame-in-flight slot was used, and
    // records them in the active global capture. Call only once that slot's fence has
    // already been waited on (see the class comment). A no-op on a slot's first-ever use: at that
    // point reset() has never run for it (record_commands() — which calls reset() — hasn't been
    // reached yet for this slot the very first time draw_frame() visits it, since fences start
    // pre-signaled specifically so the first max_frames_in_flight draw_frame calls don't block),
    // so its query pool holds no valid (reset-then-written) results yet; reading it anyway is a
    // Vulkan validation error ("query not reset"), not just stale/garbage data.
    auto readback(VkDevice device, std::uint32_t frame_in_flight_index) const noexcept -> void;

private:
    static constexpr std::uint32_t k_zone_count  = static_cast<std::uint32_t>(gpu_zone_id::count);
    static constexpr std::uint32_t k_query_count = k_zone_count * 2;

    static auto zone_name(gpu_zone_id zone) noexcept -> const char*;

    std::vector<graphics::vk_query_pool> m_v_query_pool;
    std::vector<bool>                    m_v_primed;
    std::vector<std::uint64_t>           m_v_capture_ids;
    std::vector<perf_context>            m_v_contexts;
    double                               m_timestamp_period_ns{1.0};
    bool                                 m_wz_supported{false};
};
