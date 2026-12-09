#include "perf/gpu_timestamps.hpp"
#include "graphics/device_context.hpp"
#include "graphics/vk_util.hpp"
#include "perf/capture.hpp"


namespace {

auto zone_query_index(gpu_zone_id zone, bool wz_end) noexcept -> std::uint32_t {
    return static_cast<std::uint32_t>(zone) * 2 + (wz_end ? 1u : 0u);
}

} // namespace

auto gpu_zone_recorder::zone_name(gpu_zone_id zone) noexcept -> const char* {
    switch (zone) {
    case gpu_zone_id::frame:
        return "gpu:frame";
    case gpu_zone_id::gbuffer:
        return "gpu:gbuffer";
    case gpu_zone_id::resolve:
        return "gpu:resolve";
    case gpu_zone_id::swapchain_pass:
        return "gpu:swapchain_pass";
    default:
        return "gpu:?";
    }
}

auto gpu_zone_recorder::initialize(VkPhysicalDevice physical_device, std::uint32_t queue_family, std::uint32_t frame_in_flight_count)
    -> void {
    m_wz_supported = false;
    m_v_query_pool.clear();

    const auto queue_families = graphics::vk_enum(vkGetPhysicalDeviceQueueFamilyProperties, physical_device);
    if (queue_family >= queue_families.size() || queue_families[queue_family].timestampValidBits == 0)
        return; // this device/queue can't time anything — GPU zones silently stay disabled

    VkPhysicalDeviceProperties properties{};
    vkGetPhysicalDeviceProperties(physical_device, &properties);
    m_timestamp_period_ns = static_cast<double>(properties.limits.timestampPeriod);
    if (m_timestamp_period_ns <= 0.0)
        return;

    const VkDevice device = graphics::device_context::instance().device();
    m_v_query_pool.reserve(frame_in_flight_count);
    for (std::uint32_t i = 0; i < frame_in_flight_count; ++i) {
        const VkQueryPoolCreateInfo pool_info{
            .sType      = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
            .queryType  = VK_QUERY_TYPE_TIMESTAMP,
            .queryCount = k_query_count,
        };
        auto& pool = m_v_query_pool.emplace_back();
        graphics::throw_if_vk_fail(vkCreateQueryPool(device, &pool_info, nullptr, pool.put(device)), "vkCreateQueryPool");
    }
    m_v_primed.assign(frame_in_flight_count, false);
    m_v_capture_ids.assign(frame_in_flight_count, 0);
    m_v_contexts.resize(frame_in_flight_count);

    m_wz_supported = true;
}

auto gpu_zone_recorder::shutdown() noexcept -> void {
    m_v_query_pool.clear(); // each vk_query_pool's own destructor calls vkDestroyQueryPool while the device is still alive
    m_v_primed.clear();
    m_v_capture_ids.clear();
    m_v_contexts.clear();
    m_wz_supported = false;
}

auto gpu_zone_recorder::reset(VkCommandBuffer command_buffer, std::uint32_t frame_in_flight_index) noexcept -> void {
    if (!m_wz_supported)
        return;
    const auto capture                     = active_perf_capture_id();
    m_v_capture_ids[frame_in_flight_index] = capture;
    m_v_contexts[frame_in_flight_index]    = t_perf_context;
    m_v_primed[frame_in_flight_index]      = capture != 0;
    if (!capture)
        return;
    vkCmdResetQueryPool(command_buffer, m_v_query_pool[frame_in_flight_index].get(), 0, k_query_count);
}

auto gpu_zone_recorder::write_begin(VkCommandBuffer command_buffer, std::uint32_t frame_in_flight_index, gpu_zone_id zone) const noexcept
    -> void {
    if (!m_wz_supported || !m_v_primed[frame_in_flight_index])
        return;
    vkCmdWriteTimestamp(
        command_buffer,
        VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
        m_v_query_pool[frame_in_flight_index].get(),
        zone_query_index(zone, false));
}

auto gpu_zone_recorder::write_end(VkCommandBuffer command_buffer, std::uint32_t frame_in_flight_index, gpu_zone_id zone) const noexcept
    -> void {
    if (!m_wz_supported || !m_v_primed[frame_in_flight_index])
        return;
    vkCmdWriteTimestamp(
        command_buffer,
        VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
        m_v_query_pool[frame_in_flight_index].get(),
        zone_query_index(zone, true));
}

auto gpu_zone_recorder::readback(VkDevice device, std::uint32_t frame_in_flight_index) const noexcept -> void {
    if (!m_wz_supported || !m_v_primed[frame_in_flight_index])
        return;

    const auto capture = m_v_capture_ids[frame_in_flight_index];
    if (!capture || capture != active_perf_capture_id())
        return;

    std::array<std::uint64_t, k_query_count> ticks{};
    const VkResult                           result = vkGetQueryPoolResults(
        device,
        m_v_query_pool[frame_in_flight_index].get(),
        0,
        k_query_count,
        sizeof(ticks),
        ticks.data(),
        sizeof(std::uint64_t),
        VK_QUERY_RESULT_64_BIT);
    if (result != VK_SUCCESS)
        return; // best-effort: a transient readback failure just drops this frame's GPU zones, never fatal

    // Rebase the GPU clock domain onto the CPU's steady_clock at this exact moment: the fence
    // wait that made this readback safe just proved the frame's GPU work (including its final
    // "frame" zone's end timestamp) is complete, so "now" is a reasonable stand-in for when that
    // last GPU timestamp actually happened — see the class comment for why this is an
    // approximation, not true VK_EXT_calibrated_timestamps alignment.
    const double reference_gpu_ns = static_cast<double>(ticks[zone_query_index(gpu_zone_id::frame, true)]) * m_timestamp_period_ns;
    const double reference_cpu_ns =
        std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now().time_since_epoch()).count();
    const double offset_ns = reference_cpu_ns - reference_gpu_ns;

    for (std::uint32_t zone_index = 0; zone_index < k_zone_count; ++zone_index) {
        const auto          zone        = static_cast<gpu_zone_id>(zone_index);
        const std::uint64_t begin_ticks = ticks[zone_query_index(zone, false)];
        const std::uint64_t end_ticks   = ticks[zone_query_index(zone, true)];
        if (end_ticks <= begin_ticks)
            continue; // zone never got written this frame (e.g. swapchain pass skipped) — nothing to report

        const auto begin_ns = static_cast<std::int64_t>(static_cast<double>(begin_ticks) * m_timestamp_period_ns + offset_ns);
        const auto end_ns   = static_cast<std::int64_t>(static_cast<double>(end_ticks) * m_timestamp_period_ns + offset_ns);

        record_perf_event({
                              .name    = zone_name(zone),
                              .start   = std::chrono::steady_clock::time_point{std::chrono::nanoseconds{begin_ns}},
                              .end     = std::chrono::steady_clock::time_point{std::chrono::nanoseconds{end_ns}},
                              .kind    = zone_kind::gpu,
                              .context = m_v_contexts[frame_in_flight_index],
                          },
                          capture);
    }
}
