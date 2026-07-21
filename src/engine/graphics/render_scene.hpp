#pragma once

#include "engine/graphics/pipeline_primary/pipeline_primary.hpp"
#include "engine/graphics/pipeline_simple/pipeline_simple.hpp"
#include "engine/graphics/render_common.hpp"

#include <glm/ext/matrix_float4x4.hpp>
#include <glm/ext/vector_float3.hpp>

#include <span>
#include <utility>

class render_scene {
public:
    auto create_simple(rendered_object_simple object) -> handle_rendered_object_simple {
        return m_simple.create(std::move(object));
    }

    auto create_primary(rendered_object_primary object) -> handle_rendered_object_primary {
        return m_primary.create(std::move(object));
    }

    auto destroy(handle_rendered_object_simple handle) noexcept -> void {
        m_simple.destroy(handle);
    }

    auto destroy(handle_rendered_object_primary handle) noexcept -> void {
        m_primary.destroy(handle);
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

    auto simple_objects() noexcept -> std::span<rendered_object_simple> {
        return m_simple.items();
    }

    auto simple_objects() const noexcept -> std::span<const rendered_object_simple> {
        return m_simple.items();
    }

    auto primary_objects() noexcept -> std::span<rendered_object_primary> {
        return m_primary.items();
    }

    auto primary_objects() const noexcept -> std::span<const rendered_object_primary> {
        return m_primary.items();
    }

    auto clear() noexcept -> void {
        m_simple.clear();
        m_primary.clear();
    }

private:
    compact_render_pool<rendered_object_simple, handle_rendered_object_simple>   m_simple;
    compact_render_pool<rendered_object_primary, handle_rendered_object_primary> m_primary;
};

struct render_submit_desc {
    const render_scene* p_scene{nullptr};
    render_view*        p_view{nullptr};
    frame_upload_ring*  p_frame_uploads{nullptr};

    std::span<const external_render_target> color_targets;
    external_render_target                  depth_target;
    lighting_frame_data                     lighting;
    glm::mat4                               world_to_clip{1.0f};
    glm::vec3                               camera_world_position{0.0f};
};
