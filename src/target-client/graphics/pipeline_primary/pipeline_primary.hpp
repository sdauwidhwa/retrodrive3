#pragma once

#include "exception.hpp"
#include "graphics/device_context.hpp"
#include "graphics/gpu_buffer.hpp"
#include "graphics/gpu_image.hpp"
#include "graphics/gpu_queue.hpp"
#include "graphics/gpu_texture.hpp"
#include "graphics/pipeline_primary/mesh_simple.hpp"
#include "graphics/pipeline_primary/shading_simple_pbr.hpp"
#include "graphics/render_common.hpp"
#include "graphics/render_view_gpu.hpp"
#include "graphics/shader_manager.hpp"
#include "graphics/spatial.hpp"
#include "graphics/vk_obj_raii.hpp"
#include "graphics/vk_util.hpp"
#include "perf/gpu_timestamps.hpp"
#include "perf/zone_marker.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <utility>
#include <vector>
#include <vulkan/vulkan.h>

#include <glm/common.hpp>
#include <glm/ext/matrix_float4x4.hpp>
#include <glm/ext/matrix_transform.hpp>
#include <glm/ext/vector_double3.hpp>
#include <glm/ext/vector_float3.hpp>
#include <glm/ext/vector_float4.hpp>
#include <glm/matrix.hpp>

namespace graphics {

enum class primary_meshing_kind : std::uint8_t {
    simple,
    skinned,
};

enum class primary_shading_kind : std::uint8_t {
    simple_pbr,
};

// Written into the G-buffer ids channel for pixels no primary object covers, so the resolve pass
// can early-out before touching any bindless material texture.
inline constexpr std::uint32_t k_primary_shading_type_id_none{0xFFFFu};

struct rendered_object_primary {
    // High-precision translation plus a small float transform. The final shader matrix is built
    // per view after subtracting render_submit_desc::render_origin_world.
    glm::dvec3                 world_anchor{0.0};
    glm::mat4                  local_to_anchor{1.0f};
    primary_meshing_kind       meshing{primary_meshing_kind::simple};
    primary_shading_kind       shading{primary_shading_kind::simple_pbr};
    primary_meshing_simple     simple_mesh;
    primary_shading_simple_pbr simple_pbr;
    bool                       wz_visible{true};
};

class pipeline_primary {
public:
    pipeline_primary() = default;

    ~pipeline_primary() {
        reset();
    }

    pipeline_primary(const pipeline_primary&)                    = delete;
    auto operator=(const pipeline_primary&) -> pipeline_primary& = delete;
    pipeline_primary(pipeline_primary&&)                         = delete;
    auto operator=(pipeline_primary&&) -> pipeline_primary&      = delete;

    auto initialize(shader_manager&              shader_manager,
                    const std::filesystem::path& shader_directory,
                    render_view_formats          view_formats,
                    VkFormat                     output_format,
                    std::uint32_t                max_frames_in_flight = 1) -> void {
        reset();
        m_max_frames_in_flight = std::max<std::uint32_t>(1, max_frames_in_flight);

        m_gbuffer_vertex_shader   = shader_manager.load(shader_directory / "primary_mesh_simple_gbuffer.vert.hlsl", L"vs_6_7");
        m_gbuffer_fragment_shader = shader_manager.load(shader_directory / "primary_mesh_simple_gbuffer.frag.hlsl", L"ps_6_7");
        m_shadow_vertex_shader    = shader_manager.load(shader_directory / "primary_mesh_simple_shadow.vert.hlsl", L"vs_6_7");
        m_resolve_vertex_shader   = shader_manager.load(shader_directory / "primary_shading_simple_pbr_resolve.vert.hlsl", L"vs_6_7");
        m_resolve_fragment_shader = shader_manager.load(shader_directory / "primary_shading_simple_pbr_resolve.frag.hlsl", L"ps_6_7");

        const VkDevice device = device_context::instance().device();

        {
            // Bindless material atlas: base color / normal / metallic-roughness textures, indexed
            // per-pixel by the material_id fetched from the G-buffer ids channel at resolve time,
            // plus the per-material factor constants (base_color_factor, metallic_factor,
            // roughness_factor, normal_scale, emissive_strength) that travel with the same
            // material_id instead of being baked into the G-buffer per object. Array size
            // (k_max_materials) must match the fixed-size arrays declared in
            // primary_shading_simple_pbr_resolve.frag.hlsl.
            //
            // Ideally each texture's sampler would travel with it as one VK_DESCRIPTOR_TYPE_
            // COMBINED_IMAGE_SAMPLER descriptor per array entry, but DXC cannot compile
            // [[vk::combinedImageSampler]] against a resource *array* (confirmed compiler
            // limitation, not a usage mistake: https://github.com/microsoft/DirectXShaderCompiler/
            // issues/4988) — it only supports that attribute on a single non-array resource pair.
            // So each texture type instead gets its own parallel bindless SAMPLER array, indexed by
            // the same material_id as its texture array: still every material's own gpu_texture
            // sampler (mip/anisotropy tuned to that texture) reaches the shader, just as two
            // same-indexed descriptors instead of one combined one.
            const std::array<VkDescriptorBindingFlags, 7> binding_flags{
                VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT,
                VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT,
                VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT,
                VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT,
                VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT,
                VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT,
                0,
            };
            const VkDescriptorSetLayoutBindingFlagsCreateInfo binding_flags_info{
                .sType         = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO,
                .bindingCount  = static_cast<std::uint32_t>(binding_flags.size()),
                .pBindingFlags = binding_flags.data(),
            };
            const std::array<VkDescriptorSetLayoutBinding, 7> bindings{
                VkDescriptorSetLayoutBinding{
                                             .binding         = 0,
                                             .descriptorType  = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                                             .descriptorCount = k_max_materials,
                                             .stageFlags      = VK_SHADER_STAGE_FRAGMENT_BIT,
                                             },
                VkDescriptorSetLayoutBinding{
                                             .binding         = 1,
                                             .descriptorType  = VK_DESCRIPTOR_TYPE_SAMPLER,
                                             .descriptorCount = k_max_materials,
                                             .stageFlags      = VK_SHADER_STAGE_FRAGMENT_BIT,
                                             },
                VkDescriptorSetLayoutBinding{
                                             .binding         = 2,
                                             .descriptorType  = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                                             .descriptorCount = k_max_materials,
                                             .stageFlags      = VK_SHADER_STAGE_FRAGMENT_BIT,
                                             },
                VkDescriptorSetLayoutBinding{
                                             .binding         = 3,
                                             .descriptorType  = VK_DESCRIPTOR_TYPE_SAMPLER,
                                             .descriptorCount = k_max_materials,
                                             .stageFlags      = VK_SHADER_STAGE_FRAGMENT_BIT,
                                             },
                VkDescriptorSetLayoutBinding{
                                             .binding         = 4,
                                             .descriptorType  = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                                             .descriptorCount = k_max_materials,
                                             .stageFlags      = VK_SHADER_STAGE_FRAGMENT_BIT,
                                             },
                VkDescriptorSetLayoutBinding{
                                             .binding         = 5,
                                             .descriptorType  = VK_DESCRIPTOR_TYPE_SAMPLER,
                                             .descriptorCount = k_max_materials,
                                             .stageFlags      = VK_SHADER_STAGE_FRAGMENT_BIT,
                                             },
                VkDescriptorSetLayoutBinding{
                                             .binding         = 6,
                                             .descriptorType  = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                             .descriptorCount = 1,
                                             .stageFlags      = VK_SHADER_STAGE_FRAGMENT_BIT,
                                             },
            };
            const VkDescriptorSetLayoutCreateInfo layout_info{
                .sType        = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                .pNext        = &binding_flags_info,
                .flags        = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT,
                .bindingCount = static_cast<std::uint32_t>(bindings.size()),
                .pBindings    = bindings.data(),
            };
            throw_if_vk_fail(vkCreateDescriptorSetLayout(device, &layout_info, nullptr, m_material_set_layout.put(device)),
                             "vkCreateDescriptorSetLayout");

            const std::array<VkDescriptorPoolSize, 3> pool_sizes{
                VkDescriptorPoolSize{.type = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,  .descriptorCount = k_max_materials * 3},
                VkDescriptorPoolSize{.type = VK_DESCRIPTOR_TYPE_SAMPLER,        .descriptorCount = k_max_materials * 3},
                VkDescriptorPoolSize{.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 1                  },
            };
            const VkDescriptorPoolCreateInfo pool_info{
                .sType         = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                .flags         = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT,
                .maxSets       = 1,
                .poolSizeCount = static_cast<std::uint32_t>(pool_sizes.size()),
                .pPoolSizes    = pool_sizes.data(),
            };
            throw_if_vk_fail(vkCreateDescriptorPool(device, &pool_info, nullptr, m_material_descriptor_pool.put(device)), "vkCreateDescriptorPool");

            const VkDescriptorSetLayout       set_layout = m_material_set_layout.get();
            const VkDescriptorSetAllocateInfo allocate_info{
                .sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                .descriptorPool     = m_material_descriptor_pool.get(),
                .descriptorSetCount = 1,
                .pSetLayouts        = &set_layout,
            };
            throw_if_vk_fail(vkAllocateDescriptorSets(device, &allocate_info, &m_material_set), "vkAllocateDescriptorSets");

            // One factors slot per material_id; contents are updated with plain host writes
            // (gpu_buffer::upload_blocking), never by rewriting the descriptor itself, so this
            // binding needs no update-after-bind flag despite streaming in after first use.
            m_material_factors_buffer.create(
                static_cast<VkDeviceSize>(k_max_materials) * sizeof(primary_pbr_material_factors),
                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);

            const VkDescriptorBufferInfo factors_buffer_write{
                .buffer = m_material_factors_buffer.handle(),
                .range  = VK_WHOLE_SIZE,
            };
            const VkWriteDescriptorSet factors_write{
                .sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .dstSet          = m_material_set,
                .dstBinding      = 6,
                .descriptorCount = 1,
                .descriptorType  = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                .pBufferInfo     = &factors_buffer_write,
            };
            vkUpdateDescriptorSets(device, 1, &factors_write, 0, nullptr);
        }
        {
            // Create descriptor resources for sampling G-buffer attachments during resolve: just
            // the ids + raw surface attributes + depth, no material texture ever lives here.
            std::array<VkDescriptorSetLayoutBinding, 11> bindings{};
            for (std::uint32_t binding = 0; binding <= 8; ++binding) {
                bindings[binding] = {
                    .binding         = binding,
                    .descriptorType  = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                    .descriptorCount = 1,
                    .stageFlags      = VK_SHADER_STAGE_FRAGMENT_BIT,
                };
            }
            bindings[9] = {
                .binding         = 9,
                .descriptorType  = VK_DESCRIPTOR_TYPE_SAMPLER,
                .descriptorCount = 1,
                .stageFlags      = VK_SHADER_STAGE_FRAGMENT_BIT,
            };
            bindings[10] = {
                .binding         = 10,
                .descriptorType  = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                .descriptorCount = 1,
                .stageFlags      = VK_SHADER_STAGE_FRAGMENT_BIT,
            };
            const VkDescriptorSetLayoutCreateInfo layout_info{
                .sType        = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                .bindingCount = static_cast<std::uint32_t>(bindings.size()),
                .pBindings    = bindings.data(),
            };
            throw_if_vk_fail(vkCreateDescriptorSetLayout(device, &layout_info, nullptr, m_resolve_set_layout.put(device)),
                             "vkCreateDescriptorSetLayout");

            // One set per frame-in-flight slot: this set is rewritten every frame to point at
            // that frame's G-buffer image views (see write_resolve_descriptors), and with more
            // than one frame in flight a previous frame's command buffer can still have its own
            // set bound and in use on the GPU while the next frame is being recorded — a single
            // shared set (created without UPDATE_AFTER_BIND, unlike the material atlas above)
            // would make that rewrite illegal and unsafe.
            const std::array<VkDescriptorPoolSize, 3> pool_sizes{
                VkDescriptorPoolSize{
                                     .type            = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                                     .descriptorCount = 9 * m_max_frames_in_flight,
                                     },
                VkDescriptorPoolSize{.type = VK_DESCRIPTOR_TYPE_SAMPLER, .descriptorCount = m_max_frames_in_flight},
                VkDescriptorPoolSize{.type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .descriptorCount = m_max_frames_in_flight},
            };
            const VkDescriptorPoolCreateInfo pool_info{
                .sType         = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                .maxSets       = m_max_frames_in_flight,
                .poolSizeCount = static_cast<std::uint32_t>(pool_sizes.size()),
                .pPoolSizes    = pool_sizes.data(),
            };
            throw_if_vk_fail(vkCreateDescriptorPool(device, &pool_info, nullptr, m_resolve_descriptor_pool.put(device)), "vkCreateDescriptorPool");

            const std::vector<VkDescriptorSetLayout> set_layouts(m_max_frames_in_flight, m_resolve_set_layout.get());
            m_v_resolve_descriptor_set.resize(m_max_frames_in_flight);
            const VkDescriptorSetAllocateInfo allocate_info{
                .sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                .descriptorPool     = m_resolve_descriptor_pool.get(),
                .descriptorSetCount = m_max_frames_in_flight,
                .pSetLayouts        = set_layouts.data(),
            };
            throw_if_vk_fail(vkAllocateDescriptorSets(device, &allocate_info, m_v_resolve_descriptor_set.data()), "vkAllocateDescriptorSets");

            m_v_resolve_frame_buffer.resize(m_max_frames_in_flight);
            for (gpu_buffer& buffer : m_v_resolve_frame_buffer) {
                buffer.create(
                    sizeof(resolve_frame_constants),
                    VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
            }

            const VkSamplerCreateInfo shadow_sampler_info{
                .sType                   = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
                .magFilter               = VK_FILTER_LINEAR,
                .minFilter               = VK_FILTER_LINEAR,
                .mipmapMode              = VK_SAMPLER_MIPMAP_MODE_NEAREST,
                .addressModeU            = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER,
                .addressModeV            = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER,
                .addressModeW            = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER,
                .compareEnable           = VK_TRUE,
                .compareOp               = VK_COMPARE_OP_LESS_OR_EQUAL,
                .borderColor             = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE,
                .unnormalizedCoordinates = VK_FALSE,
            };
            throw_if_vk_fail(vkCreateSampler(device, &shadow_sampler_info, nullptr, m_shadow_sampler.put(device)), "vkCreateSampler");
        }
        {
            // Create the G-buffer and resolve pipeline layouts after their descriptor layouts
            // exist. The G-buffer pass never samples a texture any more, so it needs no
            // descriptor sets at all — only the resolve pass binds the G-buffer-read set (0) and
            // the bindless material atlas (1).
            const VkPushConstantRange gbuffer_push{
                .stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                .offset     = 0,
                .size       = sizeof(gbuffer_push_constants),
            };
            const VkPipelineLayoutCreateInfo gbuffer_layout_info{
                .sType                  = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                .pushConstantRangeCount = 1,
                .pPushConstantRanges    = &gbuffer_push,
            };

            const VkPushConstantRange shadow_push{
                .stageFlags = VK_SHADER_STAGE_VERTEX_BIT,
                .offset     = 0,
                .size       = sizeof(shadow_push_constants),
            };
            const VkPipelineLayoutCreateInfo shadow_layout_info{
                .sType                  = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                .pushConstantRangeCount = 1,
                .pPushConstantRanges    = &shadow_push,
            };

            const std::array<VkDescriptorSetLayout, 2> resolve_set_layouts{m_resolve_set_layout.get(), m_material_set_layout.get()};
            const VkPipelineLayoutCreateInfo           resolve_layout_info{
                .sType          = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                .setLayoutCount = static_cast<std::uint32_t>(resolve_set_layouts.size()),
                .pSetLayouts    = resolve_set_layouts.data(),
            };

            throw_if_vk_fail(vkCreatePipelineLayout(device, &gbuffer_layout_info, nullptr, m_gbuffer_pipeline_layout.put(device)),
                             "vkCreatePipelineLayout");
            throw_if_vk_fail(vkCreatePipelineLayout(device, &shadow_layout_info, nullptr, m_shadow_pipeline_layout.put(device)),
                             "vkCreatePipelineLayout");
            throw_if_vk_fail(vkCreatePipelineLayout(device, &resolve_layout_info, nullptr, m_resolve_pipeline_layout.put(device)),
                             "vkCreatePipelineLayout");
        }
        create_pipelines(view_formats, output_format);
    }

    auto upload_mesh_blocking(std::span<const primary_meshing_simple_vertex> vertices,
                              std::span<const std::uint32_t>                 indices               = {},
                              std::span<const handle_primary_pbr_material>   material_dependencies = {}) -> handle_mesh_asset {
        perf_zone_cpu zone("primary_mesh_allocate_and_copy");
        if (validate_primary_mesh_cpu(vertices, indices, material_dependencies) != primary_mesh_validation_error::none)
            throw engine_exception(engine_error_code::vulkan_call_failed, "pipeline_primary::upload_mesh_blocking (invalid mesh)");
        for (handle_primary_pbr_material dependency : material_dependencies) {
            if (!m_materials.get(dependency))
                throw engine_exception(engine_error_code::vulkan_call_failed, "pipeline_primary::upload_mesh_blocking (dead material dependency)");
        }

        constexpr VkMemoryPropertyFlags memory_properties = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;

        primary_gpu_mesh mesh;
        mesh.material_dependencies.assign(material_dependencies.begin(), material_dependencies.end());
        mesh.wz_uses_object_material = std::any_of(vertices.begin(), vertices.end(), [](const primary_meshing_simple_vertex& vertex) {
            return vertex.material_slot == k_primary_material_from_object;
        });
        glm::dvec3 minimum{vertices.front().position};
        glm::dvec3 maximum{vertices.front().position};
        for (const primary_meshing_simple_vertex& vertex : vertices) {
            minimum = glm::min(minimum, glm::dvec3{vertex.position});
            maximum = glm::max(maximum, glm::dvec3{vertex.position});
        }
        const glm::dvec3 precise_center      = (minimum + maximum) * 0.5;
        const glm::dvec3 precise_half_extent = (maximum - minimum) * 0.5;
        mesh.local_bounds                    = {
            .center      = glm::vec3{precise_center},
            .half_extent = glm::vec3{precise_half_extent},
        };
        if (!mesh.local_bounds.wz_bounded())
            throw engine_exception(engine_error_code::vulkan_call_failed, "pipeline_primary::upload_mesh_blocking (unrepresentable bounds)");
        mesh.vertex_buffer.create(vertices.size_bytes(), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, memory_properties);
        mesh.vertex_buffer.upload_blocking(std::as_bytes(vertices));
        mesh.vertex_count = static_cast<std::uint32_t>(vertices.size());

        if (!indices.empty()) {
            mesh.index_buffer.create(indices.size_bytes(), VK_BUFFER_USAGE_INDEX_BUFFER_BIT, memory_properties);
            mesh.index_buffer.upload_blocking(std::as_bytes(indices));
            mesh.index_count = static_cast<std::uint32_t>(indices.size());
        }

        return m_meshes.create(std::move(mesh));
    }

    // Invalidates a mesh for future command-buffer recording without freeing its buffers yet.
    // The renderer owns the corresponding fence/submission bookkeeping and calls
    // destroy_retired_mesh() only after it has proved every submission that could reference the
    // buffers is complete. Keeping these two operations separate is what lets a streamed chunk
    // disappear immediately without racing frames already executing on the GPU.
    auto begin_mesh_retirement(handle_mesh_asset handle) noexcept -> bool {
        primary_gpu_mesh* p_mesh = m_meshes.get(handle);
        if (!p_mesh || p_mesh->wz_retiring)
            return false;

        p_mesh->wz_retiring = true;
        return true;
    }

    auto destroy_retired_mesh(handle_mesh_asset handle) noexcept -> void {
        const primary_gpu_mesh* p_mesh = m_meshes.get(handle);
        if (!p_mesh || !p_mesh->wz_retiring)
            return;

        m_meshes.destroy(handle);
    }

    auto upload_material_blocking(std::span<const texture_rgba8_desc> base_color_mips,
                                  std::span<const texture_rgba8_desc> normal_mips,
                                  std::span<const texture_rgba8_desc> metallic_roughness_mips,
                                  primary_pbr_material_factors        factors,
                                  gpu_queue                           upload_queue) -> handle_primary_pbr_material {
        if (m_material_set == VK_NULL_HANDLE)
            throw engine_exception(engine_error_code::vulkan_call_failed, "pipeline_primary::upload_material_blocking");

        primary_pbr_material_gpu material;
        material.base_color.create_2d_rgba8_blocking(base_color_mips, upload_queue);
        material.normal.create_2d_rgba8_blocking(normal_mips, upload_queue);
        material.metallic_roughness.create_2d_rgba8_blocking(metallic_roughness_mips, upload_queue);

        const handle_primary_pbr_material handle = m_materials.create(std::move(material));
        if (handle.index >= k_max_materials) {
            m_materials.destroy(handle);
            throw engine_exception(engine_error_code::vulkan_call_failed, "pipeline_primary::upload_material_blocking (material slot overflow)");
        }

        // The material's sparse pool index is stable for its lifetime (object_pool keeps
        // dense storage separate from sparse indices), so it doubles as the bindless material_id
        // written into the G-buffer and used to index the atlas below.
        const auto material_id = handle.index;
        write_material_texture_descriptors(material_id, *m_materials.get(handle));
        m_material_factors_buffer.upload_blocking(
            std::as_bytes(std::span{&factors, 1}),
            static_cast<VkDeviceSize>(material_id) * sizeof(primary_pbr_material_factors));

        return handle;
    }

    auto render_deferred(VkCommandBuffer                                                                  command_buffer,
                         std::uint32_t                                                                    frame_in_flight_index,
                         object_pool<rendered_object_primary, handle_rendered_object_primary>::const_view objects,
                         const glm::dvec3&                                                                render_origin,
                         const glm::mat4&                                                                 render_to_clip,
                         const glm::vec3&                                                                 camera_render_position,
                         const lighting_frame_data&                                                       lighting,
                         const fog_frame_data&                                                            fog,
                         float                                                                            camera_near_z,
                         float                                                                            camera_far_z,
                         gpu_render_view&                                                                 view,
                         gpu_image&                                                                       output,
                         const gpu_zone_recorder&                                                         gpu_zones) -> bool {
        const view_frustum frustum           = view_frustum::from_render_to_clip(render_to_clip);
        const bool         wz_has_renderable = !objects.empty() && !m_shadow_pipeline.wz_empty() && !m_gbuffer_pipeline.wz_empty() &&
                                               !m_resolve_pipeline.wz_empty() && [&] {
                                           // Skip the deferred path entirely when every primary object is missing or outside
                                           // this view. Culling stays per-view and never mutates rendered_object::wz_visible.
                                           for (const rendered_object_primary& object : objects) {
                                               if (wz_object_in_view(object, frustum, render_origin))
                                                   return true;
                                           }
                                           return false;
                                               }();
        if (!wz_has_renderable) {
            // gbuffer/resolve timestamps must still be written every frame, even when this pass
            // is skipped entirely — a query left reset-but-never-written this frame would make
            // renderer.hpp's readback() read an "unavailable" query, undefined per the Vulkan
            // spec without VK_QUERY_RESULT_WAIT_BIT. A zero-width begin/end pair is fine: the
            // dumped trace just shows a (correctly) instantaneous gbuffer/resolve zone that frame.
            gpu_zones.write_begin(command_buffer, frame_in_flight_index, gpu_zone_id::gbuffer);
            gpu_zones.write_end(command_buffer, frame_in_flight_index, gpu_zone_id::gbuffer);
            gpu_zones.write_begin(command_buffer, frame_in_flight_index, gpu_zone_id::resolve);
            gpu_zones.write_end(command_buffer, frame_in_flight_index, gpu_zone_id::resolve);
            return false;
        }

        const directional_shadow_frame shadows = build_directional_shadow_frame(
            render_to_clip,
            camera_render_position,
            lighting.directional_light_direction,
            camera_near_z,
            camera_far_z);
        draw_directional_shadows(command_buffer, objects, render_origin, shadows, view);

        {
            // Move G-buffer attachments into layouts required by the mesh pass.
            transition_image(
                command_buffer,
                view.gbuffer_ids(),
                VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                VK_ACCESS_SHADER_READ_BIT,
                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
            transition_image(
                command_buffer,
                view.gbuffer_normal(),
                VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                VK_ACCESS_SHADER_READ_BIT,
                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
            transition_image(
                command_buffer,
                view.gbuffer_tangent(),
                VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                VK_ACCESS_SHADER_READ_BIT,
                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
            transition_image(
                command_buffer,
                view.gbuffer_texcoord(),
                VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                VK_ACCESS_SHADER_READ_BIT,
                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
            transition_image(
                command_buffer,
                view.gbuffer_color(),
                VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                VK_ACCESS_SHADER_READ_BIT,
                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
            transition_image(
                command_buffer,
                view.gbuffer_depth(),
                VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
                0,
                VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT);
        }
        gpu_zones.write_begin(command_buffer, frame_in_flight_index, gpu_zone_id::gbuffer);
        draw_gbuffer(command_buffer, objects, render_origin, render_to_clip, frustum, view);
        gpu_zones.write_end(command_buffer, frame_in_flight_index, gpu_zone_id::gbuffer);
        {
            // Move color G-buffer attachments into shader-read layout for the resolve pass.
            transition_image(
                command_buffer,
                view.gbuffer_ids(),
                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                VK_ACCESS_SHADER_READ_BIT,
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
            transition_image(
                command_buffer,
                view.gbuffer_normal(),
                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                VK_ACCESS_SHADER_READ_BIT,
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
            transition_image(
                command_buffer,
                view.gbuffer_tangent(),
                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                VK_ACCESS_SHADER_READ_BIT,
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
            transition_image(
                command_buffer,
                view.gbuffer_texcoord(),
                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                VK_ACCESS_SHADER_READ_BIT,
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
            transition_image(
                command_buffer,
                view.gbuffer_color(),
                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                VK_ACCESS_SHADER_READ_BIT,
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
            transition_image(
                command_buffer,
                view.gbuffer_depth(),
                VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL,
                VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                VK_ACCESS_SHADER_READ_BIT,
                VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
        }
        const resolve_frame_constants frame_constants{
            .inverse_view_projection = glm::inverse(render_to_clip),
            .camera_render_position  = glm::vec4{camera_render_position, 1.0f},
            .lighting                = lighting,
            .fog_color               = fog.color,
            .fog_params              = {fog.density, fog.power, fog.min_transmittance, 0.0f},
            .render_to_shadow_clip   = shadows.render_to_clip,
            .shadow_cascade_splits   = shadows.splits,
        };
        m_v_resolve_frame_buffer[frame_in_flight_index].upload_blocking(std::as_bytes(std::span{&frame_constants, 1}));
        write_resolve_descriptors(view, frame_in_flight_index);
        gpu_zones.write_begin(command_buffer, frame_in_flight_index, gpu_zone_id::resolve);
        resolve_lighting(command_buffer, frame_in_flight_index, view.extent(), output);
        gpu_zones.write_end(command_buffer, frame_in_flight_index, gpu_zone_id::resolve);
        return true;
    }

    auto recreate_pipeline(render_view_formats view_formats, VkFormat output_format) -> void {
        reset_pipeline();
        create_pipelines(view_formats, output_format);
    }

    auto reset_pipeline() noexcept -> void {
        m_shadow_pipeline.reset();
        m_gbuffer_pipeline.reset();
        m_resolve_pipeline.reset();
    }

    auto reset() noexcept -> void {
        m_meshes.clear();
        m_materials.clear();
        m_shadow_pipeline.reset();
        m_gbuffer_pipeline.reset();
        m_resolve_pipeline.reset();
        m_shadow_pipeline_layout.reset();
        m_gbuffer_pipeline_layout.reset();
        m_resolve_pipeline_layout.reset();
        m_material_descriptor_pool.reset();
        m_resolve_descriptor_pool.reset();
        m_material_set_layout.reset();
        m_resolve_set_layout.reset();
        m_shadow_sampler.reset();
        m_material_factors_buffer.reset();
        m_material_set = VK_NULL_HANDLE;
        m_v_resolve_descriptor_set.clear();
        m_v_resolve_frame_buffer.clear();
        m_shadow_vertex_shader    = VK_NULL_HANDLE;
        m_gbuffer_vertex_shader   = VK_NULL_HANDLE;
        m_gbuffer_fragment_shader = VK_NULL_HANDLE;
        m_resolve_vertex_shader   = VK_NULL_HANDLE;
        m_resolve_fragment_shader = VK_NULL_HANDLE;
    }

private:
    static constexpr std::uint32_t k_max_materials{k_primary_material_slot_count};

    struct primary_gpu_mesh {
        gpu_buffer                               vertex_buffer;
        gpu_buffer                               index_buffer;
        std::vector<handle_primary_pbr_material> material_dependencies;
        axis_aligned_bounds                      local_bounds;
        std::uint32_t                            vertex_count{0};
        std::uint32_t                            index_count{0};
        bool                                     wz_uses_object_material{false};
        bool                                     wz_retiring{false};
    };

    struct primary_pbr_material_gpu {
        gpu_texture base_color;
        gpu_texture normal;
        gpu_texture metallic_roughness;
    };

    struct gbuffer_push_constants {
        glm::mat4     object_to_clip{1.0f};
        glm::mat4     object_to_render{1.0f};
        std::uint32_t shading_type_id{0};
        std::uint32_t material_id{0};
    };

    struct shadow_push_constants {
        glm::mat4 object_to_light_clip{1.0f};
    };

    struct resolve_frame_constants {
        glm::mat4                                                 inverse_view_projection{1.0f};
        glm::vec4                                                 camera_render_position{0.0f, 0.0f, 0.0f, 1.0f};
        lighting_frame_data                                       lighting;
        glm::vec4                                                 fog_color{0.015f, 0.02f, 0.04f, 1.0f};
        glm::vec4                                                 fog_params{1.0f / 100000.0f, 1.35f, 0.05f, 0.0f};
        std::array<glm::mat4, k_directional_shadow_cascade_count> render_to_shadow_clip{};
        glm::vec4                                                 shadow_cascade_splits{0.0f};
    };

    struct directional_shadow_frame {
        std::array<glm::mat4, k_directional_shadow_cascade_count> render_to_clip{};
        glm::vec4                                                 splits{0.0f};
    };

    auto wz_object_ready(const rendered_object_primary& object) const noexcept -> bool {
        if (!object.wz_visible || object.meshing != primary_meshing_kind::simple || object.shading != primary_shading_kind::simple_pbr)
            return false;
        if (object.simple_mesh.mesh_state != render_asset_state::ready || !object.simple_mesh.mesh)
            return false;
        const auto* p_mesh = m_meshes.get(object.simple_mesh.mesh);
        if (!p_mesh || p_mesh->wz_retiring || p_mesh->vertex_buffer.wz_empty() || p_mesh->vertex_count == 0)
            return false;
        for (handle_primary_pbr_material dependency : p_mesh->material_dependencies) {
            const primary_pbr_material_gpu* p_material = m_materials.get(dependency);
            if (!p_material || p_material->base_color.wz_empty())
                return false;
        }
        if (!p_mesh->wz_uses_object_material)
            return true;
        if (!object.simple_pbr.material.wz_ready())
            return false;
        const primary_pbr_material_gpu* p_material = m_materials.get(object.simple_pbr.material.handle);
        return p_material && !p_material->base_color.wz_empty();
    }

    auto object_to_render(const rendered_object_primary& object, const glm::dvec3& render_origin) const noexcept -> glm::mat4 {
        return world_anchor_to_render(object.world_anchor, object.local_to_anchor, render_origin);
    }

    auto wz_object_in_view(const rendered_object_primary& object,
                           const view_frustum&            frustum,
                           const glm::dvec3&              render_origin) const noexcept -> bool {
        if (!wz_object_ready(object))
            return false;
        if (!wz_world_anchor_localizable(object.world_anchor, render_origin))
            return false;
        const primary_gpu_mesh* mesh      = m_meshes.get(object.simple_mesh.mesh);
        const glm::mat4         transform = object_to_render(object, render_origin);
        if (!mesh)
            return false;
        const axis_aligned_bounds render_bounds = transform_bounds(mesh->local_bounds, transform);
        return render_bounds.wz_bounded() && frustum.intersects(render_bounds);
    }

    static auto build_directional_shadow_frame(const glm::mat4& render_to_clip,
                                               glm::vec3        camera_render_position,
                                               glm::vec4        directional_light_direction,
                                               float            camera_near_z,
                                               float            camera_far_z) noexcept -> directional_shadow_frame {
        directional_shadow_frame result;
        const float              near_z     = std::max(camera_near_z, 0.01f);
        const float              far_z      = std::max(camera_far_z, near_z + 1.0f);
        const float              shadow_far = std::min(far_z, 4096.0f);
        result.splits                       = {
            std::max(near_z + 1.0f, shadow_far / 64.0f),
            std::max(near_z + 2.0f, shadow_far / 8.0f),
            shadow_far,
            shadow_far,
        };

        const glm::mat4          inverse_view_projection = glm::inverse(render_to_clip);
        std::array<glm::vec3, 4> far_corners{};
        std::size_t              corner_index{0};
        for (float y : {-1.0f, 1.0f}) {
            for (float x : {-1.0f, 1.0f}) {
                const glm::vec4 corner_h    = inverse_view_projection * glm::vec4{x, y, 0.0f, 1.0f};
                far_corners[corner_index++] = glm::vec3{corner_h} / corner_h.w;
            }
        }

        glm::vec3   light_direction{directional_light_direction};
        const float light_length_squared = glm::dot(light_direction, light_direction);
        light_direction                  = light_length_squared > 1.0e-8f
                                               ? light_direction * glm::inversesqrt(light_length_squared)
                                               : glm::vec3{-0.35f, -0.8f, -0.45f};
        const glm::vec3 light_up         = std::abs(light_direction.y) < 0.95f ? glm::vec3{0.0f, 1.0f, 0.0f} : glm::vec3{1.0f, 0.0f, 0.0f};

        float previous_split = near_z;
        for (std::size_t cascade = 0; cascade < k_directional_shadow_cascade_count; ++cascade) {
            const float              current_split = result.splits[cascade];
            std::array<glm::vec3, 8> slice_corners{};
            for (std::size_t corner = 0; corner < far_corners.size(); ++corner) {
                const glm::vec3 far_ray   = far_corners[corner] - camera_render_position;
                slice_corners[corner]     = camera_render_position + far_ray * (previous_split / far_z);
                slice_corners[corner + 4] = camera_render_position + far_ray * (current_split / far_z);
            }

            glm::vec3 center{0.0f};
            for (const glm::vec3& corner : slice_corners)
                center += corner;
            center /= static_cast<float>(slice_corners.size());

            float radius{1.0f};
            for (const glm::vec3& corner : slice_corners)
                radius = std::max(radius, glm::length(corner - center));
            // Quantizing the extent prevents tiny camera rotations from continuously changing the
            // projection scale. Translation is stabilized below in shadow-texel units.
            radius = std::ceil(radius / 16.0f) * 16.0f;

            const glm::vec3 light_position   = center - light_direction * (radius * 2.0f);
            const glm::mat4 light_view       = glm::lookAt(light_position, center, light_up);
            glm::mat4       light_projection = glm::orthoRH_ZO(-radius, radius, -radius, radius, 0.1f, radius * 4.0f);

            constexpr float shadow_resolution{2048.0f};
            const glm::vec4 shadow_origin   = light_projection * light_view * glm::vec4{0.0f, 0.0f, 0.0f, 1.0f};
            const glm::vec2 origin_texels   = glm::vec2{shadow_origin} * (shadow_resolution * 0.5f);
            const glm::vec2 rounded_texels  = glm::round(origin_texels);
            const glm::vec2 clip_offset     = (rounded_texels - origin_texels) * (2.0f / shadow_resolution);
            light_projection[3][0]         += clip_offset.x;
            light_projection[3][1]         += clip_offset.y;

            result.render_to_clip[cascade] = light_projection * light_view;
            previous_split                 = current_split;
        }
        return result;
    }

    auto draw_directional_shadows(
        VkCommandBuffer                                                                  command_buffer,
        object_pool<rendered_object_primary, handle_rendered_object_primary>::const_view objects,
        const glm::dvec3&                                                                render_origin,
        const directional_shadow_frame&                                                  shadows,
        gpu_render_view&                                                                 view) -> void {
        vkCmdBindPipeline(command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS, m_shadow_pipeline.get());

        for (std::size_t cascade = 0; cascade < k_directional_shadow_cascade_count; ++cascade) {
            gpu_image& shadow_depth = view.shadow_depth(cascade);
            transition_image(
                command_buffer,
                shadow_depth,
                VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
                VK_ACCESS_SHADER_READ_BIT,
                VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT);

            const VkClearValue clear_depth{
                .depthStencil = {.depth = 1.0f, .stencil = 0}
            };
            const VkRenderingAttachmentInfo depth_attachment{
                .sType       = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                .imageView   = shadow_depth.view(),
                .imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
                .loadOp      = VK_ATTACHMENT_LOAD_OP_CLEAR,
                .storeOp     = VK_ATTACHMENT_STORE_OP_STORE,
                .clearValue  = clear_depth,
            };
            const VkRect2D render_area{
                .offset = {0, 0},
                .extent = shadow_depth.extent()
            };
            const VkRenderingInfo rendering_info{
                .sType            = VK_STRUCTURE_TYPE_RENDERING_INFO,
                .renderArea       = render_area,
                .layerCount       = 1,
                .pDepthAttachment = &depth_attachment,
            };
            vkCmdBeginRendering(command_buffer, &rendering_info);

            const VkViewport viewport{
                .x        = 0.0f,
                .y        = static_cast<float>(shadow_depth.extent().height),
                .width    = static_cast<float>(shadow_depth.extent().width),
                .height   = -static_cast<float>(shadow_depth.extent().height),
                .minDepth = 0.0f,
                .maxDepth = 1.0f,
            };
            vkCmdSetViewport(command_buffer, 0, 1, &viewport);
            vkCmdSetScissor(command_buffer, 0, 1, &render_area);

            const glm::mat4&   light_clip = shadows.render_to_clip[cascade];
            const view_frustum frustum    = view_frustum::from_render_to_clip(light_clip);
            for (const rendered_object_primary& object : objects) {
                if (!wz_object_in_view(object, frustum, render_origin))
                    continue;
                const primary_gpu_mesh*     mesh = m_meshes.get(object.simple_mesh.mesh);
                const shadow_push_constants push{
                    .object_to_light_clip = light_clip * object_to_render(object, render_origin),
                };
                vkCmdPushConstants(
                    command_buffer,
                    m_shadow_pipeline_layout.get(),
                    VK_SHADER_STAGE_VERTEX_BIT,
                    0,
                    sizeof(push),
                    &push);

                const VkBuffer     vertex_buffer = mesh->vertex_buffer.handle();
                const VkDeviceSize vertex_offset{0};
                vkCmdBindVertexBuffers(command_buffer, 0, 1, &vertex_buffer, &vertex_offset);
                if (mesh->index_count != 0) {
                    vkCmdBindIndexBuffer(command_buffer, mesh->index_buffer.handle(), 0, VK_INDEX_TYPE_UINT32);
                    vkCmdDrawIndexed(command_buffer, mesh->index_count, 1, 0, 0, 0);
                } else {
                    vkCmdDraw(command_buffer, mesh->vertex_count, 1, 0, 0);
                }
            }
            vkCmdEndRendering(command_buffer);

            transition_image(
                command_buffer,
                shadow_depth,
                VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL,
                VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                VK_ACCESS_SHADER_READ_BIT,
                VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
        }
    }

    static auto transition_image(VkCommandBuffer      command_buffer,
                                 gpu_image&           image,
                                 VkImageLayout        new_layout,
                                 VkAccessFlags        src_access,
                                 VkAccessFlags        dst_access,
                                 VkPipelineStageFlags src_stage,
                                 VkPipelineStageFlags dst_stage) -> void {
        if (image.get_layout() == new_layout)
            return;

        const bool                 wz_initial          = image.get_layout() == VK_IMAGE_LAYOUT_UNDEFINED;
        const VkPipelineStageFlags effective_src_stage = wz_initial ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT : src_stage;
        const VkImageMemoryBarrier barrier{
            .sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask       = wz_initial ? 0 : src_access,
            .dstAccessMask       = dst_access,
            .oldLayout           = image.get_layout(),
            .newLayout           = new_layout,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image               = image.handle(),
            .subresourceRange    = [&] {
                // Transition the whole image; render-view images are single-subresource attachments.
                const auto& metadata = image.metadata();
                return VkImageSubresourceRange{
                    .aspectMask = metadata.aspect_mask,
                    .levelCount = metadata.mip_levels,
                    .layerCount = metadata.array_layers,
                };
            }(),
        };
        vkCmdPipelineBarrier(command_buffer, effective_src_stage, dst_stage, 0, 0, nullptr, 0, nullptr, 1, &barrier);
        image.set_layout(new_layout);
    }

    auto draw_gbuffer(VkCommandBuffer                                                                  command_buffer,
                      object_pool<rendered_object_primary, handle_rendered_object_primary>::const_view objects,
                      const glm::dvec3&                                                                render_origin,
                      const glm::mat4&                                                                 render_to_clip,
                      const view_frustum&                                                              frustum,
                      gpu_render_view&                                                                 view) -> void {
        const VkClearValue clear_ids{
            .color = {.uint32 = {k_primary_shading_type_id_none, k_primary_shading_type_id_none, 0, 0}},
        };
        const VkClearValue clear_attribute{
            .color = {{0.0f, 0.0f, 0.0f, 1.0f}},
        };
        const std::array<VkRenderingAttachmentInfo, 5> color_attachments{
            VkRenderingAttachmentInfo{
                                      .sType       = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                      .imageView   = view.gbuffer_ids().view(),
                                      .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                      .loadOp      = VK_ATTACHMENT_LOAD_OP_CLEAR,
                                      .storeOp     = VK_ATTACHMENT_STORE_OP_STORE,
                                      .clearValue  = clear_ids,
                                      },
            VkRenderingAttachmentInfo{
                                      .sType       = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                      .imageView   = view.gbuffer_normal().view(),
                                      .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                      .loadOp      = VK_ATTACHMENT_LOAD_OP_CLEAR,
                                      .storeOp     = VK_ATTACHMENT_STORE_OP_STORE,
                                      .clearValue  = clear_attribute,
                                      },
            VkRenderingAttachmentInfo{
                                      .sType       = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                      .imageView   = view.gbuffer_tangent().view(),
                                      .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                      .loadOp      = VK_ATTACHMENT_LOAD_OP_CLEAR,
                                      .storeOp     = VK_ATTACHMENT_STORE_OP_STORE,
                                      .clearValue  = clear_attribute,
                                      },
            VkRenderingAttachmentInfo{
                                      .sType       = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                      .imageView   = view.gbuffer_texcoord().view(),
                                      .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                      .loadOp      = VK_ATTACHMENT_LOAD_OP_CLEAR,
                                      .storeOp     = VK_ATTACHMENT_STORE_OP_STORE,
                                      .clearValue  = clear_attribute,
                                      },
            VkRenderingAttachmentInfo{
                                      .sType       = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                      .imageView   = view.gbuffer_color().view(),
                                      .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                      .loadOp      = VK_ATTACHMENT_LOAD_OP_CLEAR,
                                      .storeOp     = VK_ATTACHMENT_STORE_OP_STORE,
                                      .clearValue  = clear_attribute,
                                      },
        };
        const VkClearValue clear_depth{
            .depthStencil = {.depth = 0.0f, .stencil = 0},
        };
        const VkRenderingAttachmentInfo depth_attachment{
            .sType       = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
            .imageView   = view.gbuffer_depth().view(),
            .imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
            .loadOp      = VK_ATTACHMENT_LOAD_OP_CLEAR,
            .storeOp     = VK_ATTACHMENT_STORE_OP_STORE,
            .clearValue  = clear_depth,
        };
        const VkRect2D render_area{
            .offset = {.x = 0, .y = 0},
            .extent = view.extent(),
        };
        const VkRenderingInfo rendering_info{
            .sType                = VK_STRUCTURE_TYPE_RENDERING_INFO,
            .renderArea           = render_area,
            .layerCount           = 1,
            .colorAttachmentCount = static_cast<std::uint32_t>(color_attachments.size()),
            .pColorAttachments    = color_attachments.data(),
            .pDepthAttachment     = &depth_attachment,
        };
        vkCmdBeginRendering(command_buffer, &rendering_info);

        const VkViewport viewport{
            .x        = 0.0f,
            .y        = static_cast<float>(view.extent().height),
            .width    = static_cast<float>(view.extent().width),
            .height   = -static_cast<float>(view.extent().height),
            .minDepth = 0.0f,
            .maxDepth = 1.0f,
        };
        vkCmdSetViewport(command_buffer, 0, 1, &viewport);
        vkCmdSetScissor(command_buffer, 0, 1, &render_area);
        vkCmdBindPipeline(command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS, m_gbuffer_pipeline.get());

        for (const rendered_object_primary& object : objects) {
            if (!wz_object_in_view(object, frustum, render_origin))
                continue;

            const auto* p_mesh = m_meshes.get(object.simple_mesh.mesh);

            const glm::mat4              object_to_render_space = object_to_render(object, render_origin);
            const gbuffer_push_constants push_constants{
                .object_to_clip   = render_to_clip * object_to_render_space,
                .object_to_render = object_to_render_space,
                .shading_type_id  = static_cast<std::uint32_t>(object.shading),
                .material_id      = p_mesh->wz_uses_object_material ? object.simple_pbr.material.handle.index : 0u,
            };
            vkCmdPushConstants(
                command_buffer,
                m_gbuffer_pipeline_layout.get(),
                VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                0,
                sizeof(push_constants),
                &push_constants);

            const VkBuffer     vertex_buffer = p_mesh->vertex_buffer.handle();
            const VkDeviceSize vertex_offset{0};
            vkCmdBindVertexBuffers(command_buffer, 0, 1, &vertex_buffer, &vertex_offset);
            if (p_mesh->index_count != 0) {
                vkCmdBindIndexBuffer(command_buffer, p_mesh->index_buffer.handle(), 0, VK_INDEX_TYPE_UINT32);
                vkCmdDrawIndexed(command_buffer, p_mesh->index_count, 1, 0, 0, 0);
            } else {
                vkCmdDraw(command_buffer, p_mesh->vertex_count, 1, 0, 0);
            }
        }

        vkCmdEndRendering(command_buffer);
    }

    auto resolve_lighting(VkCommandBuffer command_buffer,
                          std::uint32_t   frame_in_flight_index,
                          VkExtent2D      extent,
                          gpu_image&      output) -> void {
        {
            // The resolve pass writes directly into the caller-owned output image.
            transition_image(
                command_buffer,
                output,
                VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                0,
                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
        }

        const VkClearValue clear_color{
            .color = {{0.015f, 0.02f, 0.04f, 1.0f}},
        };
        const VkRenderingAttachmentInfo color_attachment{
            .sType       = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
            .imageView   = output.view(),
            .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            .loadOp      = VK_ATTACHMENT_LOAD_OP_CLEAR,
            .storeOp     = VK_ATTACHMENT_STORE_OP_STORE,
            .clearValue  = clear_color,
        };
        const VkRect2D render_area{
            .offset = {.x = 0, .y = 0},
            .extent = extent,
        };
        const VkRenderingInfo rendering_info{
            .sType                = VK_STRUCTURE_TYPE_RENDERING_INFO,
            .renderArea           = render_area,
            .layerCount           = 1,
            .colorAttachmentCount = 1,
            .pColorAttachments    = &color_attachment,
        };
        vkCmdBeginRendering(command_buffer, &rendering_info);

        const VkViewport viewport{
            .x        = 0.0f,
            .y        = static_cast<float>(extent.height),
            .width    = static_cast<float>(extent.width),
            .height   = -static_cast<float>(extent.height),
            .minDepth = 0.0f,
            .maxDepth = 1.0f,
        };
        vkCmdSetViewport(command_buffer, 0, 1, &viewport);
        vkCmdSetScissor(command_buffer, 0, 1, &render_area);
        vkCmdBindPipeline(command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS, m_resolve_pipeline.get());
        const std::array<VkDescriptorSet, 2> resolve_sets{m_v_resolve_descriptor_set[frame_in_flight_index], m_material_set};
        vkCmdBindDescriptorSets(
            command_buffer,
            VK_PIPELINE_BIND_POINT_GRAPHICS,
            m_resolve_pipeline_layout.get(),
            0,
            static_cast<std::uint32_t>(resolve_sets.size()),
            resolve_sets.data(),
            0,
            nullptr);

        vkCmdDraw(command_buffer, 3, 1, 0, 0);
        vkCmdEndRendering(command_buffer);
    }

    auto write_material_texture_descriptors(std::uint32_t material_id, const primary_pbr_material_gpu& material) -> void {
        // Texture (SAMPLED_IMAGE) and sampler (SAMPLER) are two separate same-array-element
        // descriptors rather than one COMBINED_IMAGE_SAMPLER entry — see the descriptor-layout
        // comment in initialize() for why (DXC cannot compile [[vk::combinedImageSampler]] against
        // a resource array). Each sampler write still carries this specific gpu_texture's own
        // sampler (mip/anisotropy tuned to that texture), just as its own descriptor.
        const VkDescriptorImageInfo base_color_image{
            .imageView   = material.base_color.image_view(),
            .imageLayout = material.base_color.layout(),
        };
        const VkDescriptorImageInfo base_color_sampler{.sampler = material.base_color.sampler()};
        const VkDescriptorImageInfo normal_image{
            .imageView   = material.normal.image_view(),
            .imageLayout = material.normal.layout(),
        };
        const VkDescriptorImageInfo normal_sampler{.sampler = material.normal.sampler()};
        const VkDescriptorImageInfo metallic_roughness_image{
            .imageView   = material.metallic_roughness.image_view(),
            .imageLayout = material.metallic_roughness.layout(),
        };
        const VkDescriptorImageInfo               metallic_roughness_sampler{.sampler = material.metallic_roughness.sampler()};
        const std::array<VkWriteDescriptorSet, 6> writes{
            VkWriteDescriptorSet{
                                 .sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                 .dstSet          = m_material_set,
                                 .dstBinding      = 0,
                                 .dstArrayElement = material_id,
                                 .descriptorCount = 1,
                                 .descriptorType  = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                                 .pImageInfo      = &base_color_image,
                                 },
            VkWriteDescriptorSet{
                                 .sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                 .dstSet          = m_material_set,
                                 .dstBinding      = 1,
                                 .dstArrayElement = material_id,
                                 .descriptorCount = 1,
                                 .descriptorType  = VK_DESCRIPTOR_TYPE_SAMPLER,
                                 .pImageInfo      = &base_color_sampler,
                                 },
            VkWriteDescriptorSet{
                                 .sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                 .dstSet          = m_material_set,
                                 .dstBinding      = 2,
                                 .dstArrayElement = material_id,
                                 .descriptorCount = 1,
                                 .descriptorType  = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                                 .pImageInfo      = &normal_image,
                                 },
            VkWriteDescriptorSet{
                                 .sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                 .dstSet          = m_material_set,
                                 .dstBinding      = 3,
                                 .dstArrayElement = material_id,
                                 .descriptorCount = 1,
                                 .descriptorType  = VK_DESCRIPTOR_TYPE_SAMPLER,
                                 .pImageInfo      = &normal_sampler,
                                 },
            VkWriteDescriptorSet{
                                 .sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                 .dstSet          = m_material_set,
                                 .dstBinding      = 4,
                                 .dstArrayElement = material_id,
                                 .descriptorCount = 1,
                                 .descriptorType  = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                                 .pImageInfo      = &metallic_roughness_image,
                                 },
            VkWriteDescriptorSet{
                                 .sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                 .dstSet          = m_material_set,
                                 .dstBinding      = 5,
                                 .dstArrayElement = material_id,
                                 .descriptorCount = 1,
                                 .descriptorType  = VK_DESCRIPTOR_TYPE_SAMPLER,
                                 .pImageInfo      = &metallic_roughness_sampler,
                                 },
        };
        vkUpdateDescriptorSets(device_context::instance().device(), static_cast<std::uint32_t>(writes.size()), writes.data(), 0, nullptr);
    }

    auto write_resolve_descriptors(gpu_render_view& view, std::uint32_t frame_in_flight_index) -> void {
        const VkDescriptorSet       resolve_set = m_v_resolve_descriptor_set[frame_in_flight_index];
        const VkDescriptorImageInfo ids{
            .imageView   = view.gbuffer_ids().view(),
            .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        };
        const VkDescriptorImageInfo normal{
            .imageView   = view.gbuffer_normal().view(),
            .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        };
        const VkDescriptorImageInfo tangent{
            .imageView   = view.gbuffer_tangent().view(),
            .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        };
        const VkDescriptorImageInfo texcoord{
            .imageView   = view.gbuffer_texcoord().view(),
            .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        };
        const VkDescriptorImageInfo color{
            .imageView   = view.gbuffer_color().view(),
            .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        };
        const VkDescriptorImageInfo depth{
            .imageView   = view.gbuffer_depth().view(),
            .imageLayout = VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL,
        };
        std::array<VkDescriptorImageInfo, k_directional_shadow_cascade_count> shadow_depth{};
        for (std::size_t cascade = 0; cascade < shadow_depth.size(); ++cascade) {
            shadow_depth[cascade] = {
                .imageView   = view.shadow_depth(cascade).view(),
                .imageLayout = VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL,
            };
        }
        const VkDescriptorImageInfo  shadow_sampler{.sampler = m_shadow_sampler.get()};
        const VkDescriptorBufferInfo frame_buffer{
            .buffer = m_v_resolve_frame_buffer[frame_in_flight_index].handle(),
            .range  = sizeof(resolve_frame_constants),
        };
        const std::array<VkWriteDescriptorSet, 11> writes{
            VkWriteDescriptorSet{
                                 .sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                 .dstSet          = resolve_set,
                                 .dstBinding      = 0,
                                 .descriptorCount = 1,
                                 .descriptorType  = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                                 .pImageInfo      = &ids,
                                 },
            VkWriteDescriptorSet{
                                 .sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                 .dstSet          = resolve_set,
                                 .dstBinding      = 1,
                                 .descriptorCount = 1,
                                 .descriptorType  = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                                 .pImageInfo      = &normal,
                                 },
            VkWriteDescriptorSet{
                                 .sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                 .dstSet          = resolve_set,
                                 .dstBinding      = 2,
                                 .descriptorCount = 1,
                                 .descriptorType  = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                                 .pImageInfo      = &tangent,
                                 },
            VkWriteDescriptorSet{
                                 .sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                 .dstSet          = resolve_set,
                                 .dstBinding      = 3,
                                 .descriptorCount = 1,
                                 .descriptorType  = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                                 .pImageInfo      = &texcoord,
                                 },
            VkWriteDescriptorSet{
                                 .sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                 .dstSet          = resolve_set,
                                 .dstBinding      = 4,
                                 .descriptorCount = 1,
                                 .descriptorType  = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                                 .pImageInfo      = &color,
                                 },
            VkWriteDescriptorSet{
                                 .sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                 .dstSet          = resolve_set,
                                 .dstBinding      = 5,
                                 .descriptorCount = 1,
                                 .descriptorType  = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                                 .pImageInfo      = &depth,
                                 },
            VkWriteDescriptorSet{
                                 .sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                 .dstSet          = resolve_set,
                                 .dstBinding      = 6,
                                 .descriptorCount = 1,
                                 .descriptorType  = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                                 .pImageInfo      = &shadow_depth[0],
                                 },
            VkWriteDescriptorSet{
                                 .sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                 .dstSet          = resolve_set,
                                 .dstBinding      = 7,
                                 .descriptorCount = 1,
                                 .descriptorType  = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                                 .pImageInfo      = &shadow_depth[1],
                                 },
            VkWriteDescriptorSet{
                                 .sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                 .dstSet          = resolve_set,
                                 .dstBinding      = 8,
                                 .descriptorCount = 1,
                                 .descriptorType  = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                                 .pImageInfo      = &shadow_depth[2],
                                 },
            VkWriteDescriptorSet{
                                 .sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                 .dstSet          = resolve_set,
                                 .dstBinding      = 9,
                                 .descriptorCount = 1,
                                 .descriptorType  = VK_DESCRIPTOR_TYPE_SAMPLER,
                                 .pImageInfo      = &shadow_sampler,
                                 },
            VkWriteDescriptorSet{
                                 .sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                 .dstSet          = resolve_set,
                                 .dstBinding      = 10,
                                 .descriptorCount = 1,
                                 .descriptorType  = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                                 .pBufferInfo     = &frame_buffer,
                                 },
        };
        vkUpdateDescriptorSets(device_context::instance().device(), static_cast<std::uint32_t>(writes.size()), writes.data(), 0, nullptr);
    }

    auto create_pipelines(render_view_formats view_formats, VkFormat output_format) -> void {
        create_shadow_pipeline(view_formats.shadow_depth);
        create_gbuffer_pipeline(view_formats);
        create_resolve_pipeline(output_format);
    }

    auto create_shadow_pipeline(VkFormat depth_format) -> void {
        const VkPipelineShaderStageCreateInfo vertex_stage{
            .sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage  = VK_SHADER_STAGE_VERTEX_BIT,
            .module = m_shadow_vertex_shader,
            .pName  = "main",
        };
        const VkVertexInputBindingDescription vertex_binding{
            .binding   = 0,
            .stride    = sizeof(primary_meshing_simple_vertex),
            .inputRate = VK_VERTEX_INPUT_RATE_VERTEX,
        };
        const VkVertexInputAttributeDescription position_attribute{
            .location = 0,
            .binding  = 0,
            .format   = VK_FORMAT_R32G32B32_SFLOAT,
            .offset   = offsetof(primary_meshing_simple_vertex, position),
        };
        const VkPipelineVertexInputStateCreateInfo vertex_input{
            .sType                           = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
            .vertexBindingDescriptionCount   = 1,
            .pVertexBindingDescriptions      = &vertex_binding,
            .vertexAttributeDescriptionCount = 1,
            .pVertexAttributeDescriptions    = &position_attribute,
        };
        const VkPipelineInputAssemblyStateCreateInfo input_assembly{
            .sType    = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
            .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
        };
        const VkPipelineViewportStateCreateInfo viewport_state{
            .sType         = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
            .viewportCount = 1,
            .scissorCount  = 1,
        };
        const VkPipelineRasterizationStateCreateInfo rasterization{
            .sType                   = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
            .depthClampEnable        = VK_FALSE,
            .rasterizerDiscardEnable = VK_FALSE,
            .polygonMode             = VK_POLYGON_MODE_FILL,
            .cullMode                = VK_CULL_MODE_FRONT_BIT,
            .frontFace               = VK_FRONT_FACE_COUNTER_CLOCKWISE,
            .depthBiasEnable         = VK_TRUE,
            .depthBiasConstantFactor = 1.25f,
            .depthBiasClamp          = 0.0f,
            .depthBiasSlopeFactor    = 1.75f,
            .lineWidth               = 1.0f,
        };
        const VkPipelineMultisampleStateCreateInfo multisample{
            .sType                = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
            .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
        };
        const VkPipelineDepthStencilStateCreateInfo depth_stencil{
            .sType            = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
            .depthTestEnable  = VK_TRUE,
            .depthWriteEnable = VK_TRUE,
            .depthCompareOp   = VK_COMPARE_OP_LESS_OR_EQUAL,
        };
        const VkPipelineColorBlendStateCreateInfo color_blend{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        };
        const std::array<VkDynamicState, 2>    dynamic_states{VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        const VkPipelineDynamicStateCreateInfo dynamic_state{
            .sType             = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
            .dynamicStateCount = static_cast<std::uint32_t>(dynamic_states.size()),
            .pDynamicStates    = dynamic_states.data(),
        };
        const VkPipelineRenderingCreateInfo rendering_info{
            .sType                 = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
            .depthAttachmentFormat = depth_format,
        };
        const VkGraphicsPipelineCreateInfo create_info{
            .sType               = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
            .pNext               = &rendering_info,
            .stageCount          = 1,
            .pStages             = &vertex_stage,
            .pVertexInputState   = &vertex_input,
            .pInputAssemblyState = &input_assembly,
            .pViewportState      = &viewport_state,
            .pRasterizationState = &rasterization,
            .pMultisampleState   = &multisample,
            .pDepthStencilState  = &depth_stencil,
            .pColorBlendState    = &color_blend,
            .pDynamicState       = &dynamic_state,
            .layout              = m_shadow_pipeline_layout.get(),
        };
        const VkDevice device = device_context::instance().device();
        throw_if_vk_fail(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &create_info, nullptr, m_shadow_pipeline.put(device)),
                         "vkCreateGraphicsPipelines");
    }

    auto create_gbuffer_pipeline(render_view_formats view_formats) -> void {
        const VkPipelineShaderStageCreateInfo vertex_stage{
            .sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage  = VK_SHADER_STAGE_VERTEX_BIT,
            .module = m_gbuffer_vertex_shader,
            .pName  = "main",
        };
        const VkPipelineShaderStageCreateInfo fragment_stage{
            .sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage  = VK_SHADER_STAGE_FRAGMENT_BIT,
            .module = m_gbuffer_fragment_shader,
            .pName  = "main",
        };
        const std::array<VkPipelineShaderStageCreateInfo, 2> stages{vertex_stage, fragment_stage};

        const VkVertexInputBindingDescription vertex_binding{
            .binding   = 0,
            .stride    = sizeof(primary_meshing_simple_vertex),
            .inputRate = VK_VERTEX_INPUT_RATE_VERTEX,
        };
        const std::array<VkVertexInputAttributeDescription, 6> vertex_attributes{
            VkVertexInputAttributeDescription{.location = 0, .binding = 0, .format = VK_FORMAT_R32G32B32_SFLOAT,    .offset = offsetof(primary_meshing_simple_vertex, position)     },
            VkVertexInputAttributeDescription{.location = 1, .binding = 0, .format = VK_FORMAT_R32G32B32_SFLOAT,    .offset = offsetof(primary_meshing_simple_vertex, normal)       },
            VkVertexInputAttributeDescription{.location = 2, .binding = 0, .format = VK_FORMAT_R32G32B32A32_SFLOAT, .offset = offsetof(primary_meshing_simple_vertex, tangent)      },
            VkVertexInputAttributeDescription{.location = 3, .binding = 0, .format = VK_FORMAT_R32G32_SFLOAT,       .offset = offsetof(primary_meshing_simple_vertex, texcoord)     },
            VkVertexInputAttributeDescription{.location = 4, .binding = 0, .format = VK_FORMAT_R8G8B8A8_UNORM,      .offset = offsetof(primary_meshing_simple_vertex, tint_rgba8)   },
            VkVertexInputAttributeDescription{.location = 5, .binding = 0, .format = VK_FORMAT_R16_UINT,            .offset = offsetof(primary_meshing_simple_vertex, material_slot)},
        };
        const VkPipelineVertexInputStateCreateInfo vertex_input{
            .sType                           = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
            .vertexBindingDescriptionCount   = 1,
            .pVertexBindingDescriptions      = &vertex_binding,
            .vertexAttributeDescriptionCount = static_cast<std::uint32_t>(vertex_attributes.size()),
            .pVertexAttributeDescriptions    = vertex_attributes.data(),
        };
        const VkPipelineInputAssemblyStateCreateInfo input_assembly{
            .sType    = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
            .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
        };
        const VkPipelineViewportStateCreateInfo viewport_state{
            .sType         = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
            .viewportCount = 1,
            .scissorCount  = 1,
        };
        const VkPipelineRasterizationStateCreateInfo rasterization{
            .sType       = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
            .polygonMode = VK_POLYGON_MODE_FILL,
            .cullMode    = VK_CULL_MODE_BACK_BIT,
            .frontFace   = VK_FRONT_FACE_COUNTER_CLOCKWISE,
            .lineWidth   = 1.0f,
        };
        const VkPipelineMultisampleStateCreateInfo multisample{
            .sType                = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
            .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
        };
        const VkPipelineDepthStencilStateCreateInfo depth_stencil{
            .sType            = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
            .depthTestEnable  = VK_TRUE,
            .depthWriteEnable = VK_TRUE,
            .depthCompareOp   = VK_COMPARE_OP_GREATER_OR_EQUAL,
        };
        const VkPipelineColorBlendAttachmentState blend_attachment{
            .colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT,
        };
        const std::array<VkPipelineColorBlendAttachmentState, 5> blend_attachments{
            blend_attachment,
            blend_attachment,
            blend_attachment,
            blend_attachment,
            blend_attachment};
        const VkPipelineColorBlendStateCreateInfo color_blend{
            .sType           = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
            .attachmentCount = static_cast<std::uint32_t>(blend_attachments.size()),
            .pAttachments    = blend_attachments.data(),
        };
        const std::array<VkDynamicState, 2>    dynamic_states{VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        const VkPipelineDynamicStateCreateInfo dynamic_state{
            .sType             = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
            .dynamicStateCount = static_cast<std::uint32_t>(dynamic_states.size()),
            .pDynamicStates    = dynamic_states.data(),
        };
        const std::array<VkFormat, 5> color_formats{
            view_formats.gbuffer_ids,
            view_formats.gbuffer_normal,
            view_formats.gbuffer_tangent,
            view_formats.gbuffer_texcoord,
            view_formats.gbuffer_color,
        };
        const VkPipelineRenderingCreateInfo rendering_info{
            .sType                   = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
            .colorAttachmentCount    = static_cast<std::uint32_t>(color_formats.size()),
            .pColorAttachmentFormats = color_formats.data(),
            .depthAttachmentFormat   = view_formats.gbuffer_depth,
        };
        const VkGraphicsPipelineCreateInfo create_info{
            .sType               = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
            .pNext               = &rendering_info,
            .stageCount          = static_cast<std::uint32_t>(stages.size()),
            .pStages             = stages.data(),
            .pVertexInputState   = &vertex_input,
            .pInputAssemblyState = &input_assembly,
            .pViewportState      = &viewport_state,
            .pRasterizationState = &rasterization,
            .pMultisampleState   = &multisample,
            .pDepthStencilState  = &depth_stencil,
            .pColorBlendState    = &color_blend,
            .pDynamicState       = &dynamic_state,
            .layout              = m_gbuffer_pipeline_layout.get(),
        };
        const VkDevice device = device_context::instance().device();
        throw_if_vk_fail(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &create_info, nullptr, m_gbuffer_pipeline.put(device)),
                         "vkCreateGraphicsPipelines");
    }

    auto create_resolve_pipeline(VkFormat output_format) -> void {
        const VkPipelineShaderStageCreateInfo vertex_stage{
            .sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage  = VK_SHADER_STAGE_VERTEX_BIT,
            .module = m_resolve_vertex_shader,
            .pName  = "main",
        };
        const VkPipelineShaderStageCreateInfo fragment_stage{
            .sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage  = VK_SHADER_STAGE_FRAGMENT_BIT,
            .module = m_resolve_fragment_shader,
            .pName  = "main",
        };
        const std::array<VkPipelineShaderStageCreateInfo, 2> stages{vertex_stage, fragment_stage};

        const VkPipelineVertexInputStateCreateInfo vertex_input{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
        };
        const VkPipelineInputAssemblyStateCreateInfo input_assembly{
            .sType    = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
            .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
        };
        const VkPipelineViewportStateCreateInfo viewport_state{
            .sType         = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
            .viewportCount = 1,
            .scissorCount  = 1,
        };
        const VkPipelineRasterizationStateCreateInfo rasterization{
            .sType       = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
            .polygonMode = VK_POLYGON_MODE_FILL,
            .cullMode    = VK_CULL_MODE_NONE,
            .frontFace   = VK_FRONT_FACE_COUNTER_CLOCKWISE,
            .lineWidth   = 1.0f,
        };
        const VkPipelineMultisampleStateCreateInfo multisample{
            .sType                = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
            .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
        };
        const VkPipelineColorBlendAttachmentState blend_attachment{
            .colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT,
        };
        const VkPipelineColorBlendStateCreateInfo color_blend{
            .sType           = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
            .attachmentCount = 1,
            .pAttachments    = &blend_attachment,
        };
        const std::array<VkDynamicState, 2>    dynamic_states{VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        const VkPipelineDynamicStateCreateInfo dynamic_state{
            .sType             = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
            .dynamicStateCount = static_cast<std::uint32_t>(dynamic_states.size()),
            .pDynamicStates    = dynamic_states.data(),
        };
        const VkPipelineRenderingCreateInfo rendering_info{
            .sType                   = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
            .colorAttachmentCount    = 1,
            .pColorAttachmentFormats = &output_format,
        };
        const VkGraphicsPipelineCreateInfo create_info{
            .sType               = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
            .pNext               = &rendering_info,
            .stageCount          = static_cast<std::uint32_t>(stages.size()),
            .pStages             = stages.data(),
            .pVertexInputState   = &vertex_input,
            .pInputAssemblyState = &input_assembly,
            .pViewportState      = &viewport_state,
            .pRasterizationState = &rasterization,
            .pMultisampleState   = &multisample,
            .pColorBlendState    = &color_blend,
            .pDynamicState       = &dynamic_state,
            .layout              = m_resolve_pipeline_layout.get(),
        };
        const VkDevice device = device_context::instance().device();
        throw_if_vk_fail(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &create_info, nullptr, m_resolve_pipeline.put(device)),
                         "vkCreateGraphicsPipelines");
    }

    object_pool<primary_gpu_mesh, handle_mesh_asset>                   m_meshes;
    object_pool<primary_pbr_material_gpu, handle_primary_pbr_material> m_materials;
    VkShaderModule                                                     m_shadow_vertex_shader{VK_NULL_HANDLE};
    VkShaderModule                                                     m_gbuffer_vertex_shader{VK_NULL_HANDLE};
    VkShaderModule                                                     m_gbuffer_fragment_shader{VK_NULL_HANDLE};
    VkShaderModule                                                     m_resolve_vertex_shader{VK_NULL_HANDLE};
    VkShaderModule                                                     m_resolve_fragment_shader{VK_NULL_HANDLE};
    vk_descriptor_set_layout                                           m_material_set_layout;
    vk_descriptor_set_layout                                           m_resolve_set_layout;
    vk_descriptor_pool                                                 m_material_descriptor_pool;
    vk_descriptor_pool                                                 m_resolve_descriptor_pool;
    VkDescriptorSet                                                    m_material_set{VK_NULL_HANDLE};
    std::vector<VkDescriptorSet>                                       m_v_resolve_descriptor_set; // one per frame-in-flight slot
    std::vector<gpu_buffer>                                            m_v_resolve_frame_buffer;
    std::uint32_t                                                      m_max_frames_in_flight{1};
    gpu_buffer                                                         m_material_factors_buffer;
    vk_sampler                                                         m_shadow_sampler;
    vk_pipeline_layout                                                 m_shadow_pipeline_layout;
    vk_pipeline_layout                                                 m_gbuffer_pipeline_layout;
    vk_pipeline_layout                                                 m_resolve_pipeline_layout;
    vk_pipeline                                                        m_gbuffer_pipeline;
    vk_pipeline                                                        m_shadow_pipeline;
    vk_pipeline                                                        m_resolve_pipeline;
};
} // namespace graphics
