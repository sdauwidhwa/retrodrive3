#pragma once

#include "graphics/pipeline_primary/pipeline_primary.hpp"
#include "graphics/pipeline_simple/pipeline_simple.hpp"
#include "graphics/render_common.hpp"

#include <glm/ext/matrix_float4x4.hpp>
#include <glm/ext/vector_double3.hpp>
#include <glm/ext/vector_float3.hpp>

#include <cstdint>
#include <span>
#include <utility>
#include <vector>

class render_scene {
public:
    auto create_simple(rendered_object_simple object) -> handle_rendered_object_simple {
        return m_simple.create(std::move(object));
    }

    auto create_primary(rendered_object_primary object) -> handle_rendered_object_primary {
        return m_primary.create(std::move(object));
    }

    // Does not remove the pooled CPU record immediately. The handle is tagged with the frame it was
    // queued on and removed by flush_pending_destructions() after this scene's existing N-frame
    // retirement interval (see that method). Until then, get()/simple_objects() still report the
    // object as present. GPU mesh buffers have a separate renderer-owned retirement lifecycle.
    auto destroy(handle_rendered_object_simple handle) noexcept -> void {
        m_pending_simple_destroy.push_back({.handle = handle, .queued_at_frame = m_frame_counter});
    }

    auto destroy(handle_rendered_object_primary handle) noexcept -> void {
        m_pending_primary_destroy.push_back({.handle = handle, .queued_at_frame = m_frame_counter});
    }

    // Called by the renderer once per frame, right after it confirms (via that frame-in-flight
    // slot's fence) that slot's most recent submission has completed. With max_frames_in_flight
    // slots cycling, that alone doesn't prove every other slot is also done — see flush_pending()
    // below for exactly how old an entry needs to be before that's provable. This generalizes the
    // original single-frame-in-flight version (where "queued, then the next fence wait" was
    // always old enough) to N frames in flight, not a full per-frame duplication of scene data.
    // This removes CPU render-object records only; GPU mesh retirement is tracked separately by
    // renderer submission serials, and per-object data reaches the GPU through push constants
    // baked at record time rather than a live buffer that could race with this pool.
    auto flush_pending_destructions(std::uint32_t max_frames_in_flight) noexcept -> void {
        flush_pending(m_pending_simple_destroy, m_simple, max_frames_in_flight);
        flush_pending(m_pending_primary_destroy, m_primary, max_frames_in_flight);
        ++m_frame_counter;
    }

    auto get(handle_rendered_object_simple handle) noexcept -> rendered_object_simple* {
        return m_simple.get(handle);
    }

    auto get(handle_rendered_object_simple handle) const noexcept -> const rendered_object_simple* {
        return m_simple.get(handle);
    }

    auto get(handle_rendered_object_primary handle) noexcept -> rendered_object_primary* {
        return m_primary.get(handle);
    }

    auto get(handle_rendered_object_primary handle) const noexcept -> const rendered_object_primary* {
        return m_primary.get(handle);
    }

    auto simple_objects() noexcept -> object_pool<rendered_object_simple, handle_rendered_object_simple>::view {
        return m_simple.items();
    }

    auto simple_objects() const noexcept -> object_pool<rendered_object_simple, handle_rendered_object_simple>::const_view {
        return m_simple.items();
    }

    auto primary_objects() noexcept -> object_pool<rendered_object_primary, handle_rendered_object_primary>::view {
        return m_primary.items();
    }

    auto primary_objects() const noexcept -> object_pool<rendered_object_primary, handle_rendered_object_primary>::const_view {
        return m_primary.items();
    }

    // Dynamic draws (UI/DOM quads rebuilt every frame from a frame_upload_ring allocation, see
    // dynamic_simple_draw's own comment) are queued fresh each frame — unlike simple/primary
    // objects, they're never pool-backed and never carried over, so there's no destroy() to defer:
    // the caller clears and re-queues the whole batch every frame.
    auto queue_dynamic_simple_draw(dynamic_simple_draw draw) -> void {
        m_v_dynamic_simple.push_back(draw);
    }

    auto dynamic_simple_draws() const noexcept -> std::span<const dynamic_simple_draw> {
        return m_v_dynamic_simple;
    }

    auto clear_dynamic_simple_draws() noexcept -> void {
        m_v_dynamic_simple.clear();
    }

    auto clear() noexcept -> void {
        m_simple.clear();
        m_primary.clear();
        m_pending_simple_destroy.clear();
        m_pending_primary_destroy.clear();
        m_v_dynamic_simple.clear();
        m_frame_counter = 0;
    }

private:
    template <typename THandle>
    struct pending_destroy {
        THandle       handle;
        std::uint32_t queued_at_frame;
    };

    // An entry queued at frame Q is provably safe once this call's slot's fence wait proves the
    // *same slot's* previous submission (Q frames' worth of calls ago, module-N periodic) is
    // done — which happens once max_frames_in_flight-1 *more* flush calls have completed since Q
    // (one less than the naive "N more frames" guess: at N=1 this reduces to "safe on the very
    // next call", matching the original single-frame-in-flight behavior exactly, since Vulkan
    // submissions to one queue retire in submission order, so proving that slot's last use is
    // done also proves everything submitted before it is done too).
    template <typename TData, typename THandle>
    auto flush_pending(std::vector<pending_destroy<THandle>>& pending,
                       object_pool<TData, THandle>&           pool,
                       std::uint32_t                          max_frames_in_flight) noexcept -> void {
        std::vector<pending_destroy<THandle>> still_pending;
        still_pending.reserve(pending.size());
        for (const pending_destroy<THandle>& entry : pending) {
            if (m_frame_counter - entry.queued_at_frame >= max_frames_in_flight - 1)
                pool.destroy(entry.handle);
            else
                still_pending.push_back(entry);
        }
        pending = std::move(still_pending);
    }

    object_pool<rendered_object_simple, handle_rendered_object_simple>   m_simple;
    object_pool<rendered_object_primary, handle_rendered_object_primary> m_primary;
    std::vector<pending_destroy<handle_rendered_object_simple>>          m_pending_simple_destroy;
    std::vector<pending_destroy<handle_rendered_object_primary>>         m_pending_primary_destroy;
    std::vector<dynamic_simple_draw>                                     m_v_dynamic_simple;
    std::uint32_t                                                        m_frame_counter{0};
};

class gpu_render_view;
class gpu_image;

struct render_submit_desc {
    render_scene*     p_scene{nullptr};
    gpu_render_view* p_view{nullptr};
    // Supply all three resources for an offscreen submission. The depth target is for UI.
    gpu_image*       color_target{nullptr};
    gpu_image*       depth_target{nullptr};
    lighting_frame_data                     lighting;
    fog_frame_data                          fog;
    // All primary 3D positions are relative to this high-precision origin. Screen-space simple/UI
    // draws keep their pixel coordinate system. A render_scene is not itself rebased, so two views
    // may submit the same scene with different origins.
    glm::dvec3                              render_origin_world{0.0};
    glm::mat4                               render_to_clip{1.0f};
    glm::vec3                               camera_render_position{0.0f};
    float                                   camera_near_z{0.1f};
    float                                   camera_far_z{500000.0f};
};
