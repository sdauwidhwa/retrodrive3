#pragma once

#include "engine/graphics/cpu/text.hpp"
#include "engine/graphics/render_scene.hpp"
#include "engine/graphics/renderer.hpp"
#include "engine/ui/dom_node.hpp"
#include "engine/ui/dom_text_layout.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <vector>

#include <glm/ext/vector_float2.hpp>
#include <glm/ext/vector_float4.hpp>

// Turns a laid-out dom_tree into GPU draw data every frame: walks the tree emitting one quad per
// visible background box (tinted, sampled from a 1x1 white pixel — the same trick the rest of the
// engine already uses for solid-color fallbacks) and one quad per glyph (sampled from the unifont
// atlas, using each wrapped line's already-computed start recorded by dom_layout so this never
// re-runs word-wrap), batches each texture's quads into the frame's upload ring, and queues them
// on render_scene as dynamic draws. Two batches per frame (backgrounds, glyphs), not one per node
// — pipeline_simple::draw_dynamic binds one texture per draw call, and every background shares
// the white pixel while every glyph shares the atlas.
class dom_render {
public:
    auto initialize(renderer& engine, const std::filesystem::path& unifont_path) -> void {
        m_atlas         = unifont_atlas::load(unifont_path);
        // Nearest-neighbor: same reasoning as the old ui_text_crude call site this replaces — a
        // monochrome bitmap font atlas has no business being blurred.
        m_atlas_texture = engine.upload_simple_texture_blocking(m_atlas.width(), m_atlas.height(), m_atlas.pixels(), VK_FILTER_NEAREST);

        constexpr std::array<std::byte, 4> k_white_pixel{std::byte{255}, std::byte{255}, std::byte{255}, std::byte{255}};
        m_white_texture = engine.upload_simple_texture_blocking(1, 1, k_white_pixel);
    }

    auto atlas() const noexcept -> const unifont_atlas& {
        return m_atlas;
    }

    auto submit(const dom_tree& tree,
                handle_dom_node root,
                frame_upload_ring& ring,
                render_scene& scene,
                bool wz_entombed = false,
                glm::vec2 viewport_size = {}) const -> void {
        scene.clear_dynamic_simple_draws();

        std::vector<rendered_object_simple_vertex> background_vertices;
        std::vector<std::uint32_t>                 background_indices;
        std::vector<rendered_object_simple_vertex> glyph_vertices;
        std::vector<std::uint32_t>                 glyph_indices;

        collect(tree, root, background_vertices, background_indices, glyph_vertices, glyph_indices);
        if (wz_entombed)
            append_entombment_ring(background_vertices, background_indices, viewport_size);

        queue_batch(scene, ring, background_vertices, background_indices, m_white_texture);
        queue_batch(scene, ring, glyph_vertices, glyph_indices, m_atlas_texture);
    }

private:
    static auto append_entombment_ring(std::vector<rendered_object_simple_vertex>& vertices,
                                       std::vector<std::uint32_t>& indices,
                                       glm::vec2 viewport_size) -> void {
        const float shortest_axis = std::min(viewport_size.x, viewport_size.y);
        if (shortest_axis <= 0.0f)
            return;

        constexpr std::uint32_t k_segments = 64;
        constexpr float         k_tau      = 6.28318530717958647692f;
        constexpr float         k_depth    = 1000.0f; // in front of ordinary DOM content
        constexpr glm::vec4     k_color{0.0f, 0.0f, 0.0f, 0.72f};
        const glm::vec2 center       = viewport_size * 0.5f;
        const float     outer_radius = shortest_axis * 0.42f;
        const float     thickness    = std::clamp(shortest_axis * 0.04f, 18.0f, 36.0f);
        const float     inner_radius = std::max(0.0f, outer_radius - thickness);
        const auto      base         = static_cast<std::uint32_t>(vertices.size());

        vertices.reserve(vertices.size() + (k_segments + 1) * 2);
        indices.reserve(indices.size() + k_segments * 6);
        for (std::uint32_t i = 0; i <= k_segments; ++i) {
            const float angle = k_tau * static_cast<float>(i) / static_cast<float>(k_segments);
            const glm::vec2 direction{std::cos(angle), std::sin(angle)};
            vertices.push_back({
                .position = {center + direction * outer_radius, k_depth},
                .color    = k_color,
                .texcoord = {0.0f, 0.0f},
            });
            vertices.push_back({
                .position = {center + direction * inner_radius, k_depth},
                .color    = k_color,
                .texcoord = {0.0f, 0.0f},
            });
        }
        for (std::uint32_t i = 0; i < k_segments; ++i) {
            const std::uint32_t outer_0 = base + i * 2;
            const std::uint32_t inner_0 = outer_0 + 1;
            const std::uint32_t outer_1 = outer_0 + 2;
            const std::uint32_t inner_1 = outer_0 + 3;
            indices.insert(indices.end(), {outer_0, outer_1, inner_1, outer_0, inner_1, inner_0});
        }
    }

    auto collect(const dom_tree&                             tree,
                 handle_dom_node                             handle,
                 std::vector<rendered_object_simple_vertex>& background_vertices,
                 std::vector<std::uint32_t>&                 background_indices,
                 std::vector<rendered_object_simple_vertex>& glyph_vertices,
                 std::vector<std::uint32_t>&                 glyph_indices) const -> void {
        const dom_node* p_node = tree.get(handle);
        if (!p_node)
            return;

        if (p_node->kind == dom_node_kind::box && p_node->style.background_color.w > 0.0f) {
            push_quad(
                background_vertices,
                background_indices,
                p_node->computed_position,
                p_node->computed_size,
                p_node->computed_depth,
                p_node->style.background_color,
                glm::vec2{0.0f, 0.0f},
                glm::vec2{1.0f, 1.0f});
        }

        if (p_node->kind == dom_node_kind::text)
            emit_text(*p_node, glyph_vertices, glyph_indices);

        for (handle_dom_node child : p_node->v_children)
            collect(tree, child, background_vertices, background_indices, glyph_vertices, glyph_indices);
    }

    auto emit_text(const dom_node& node, std::vector<rendered_object_simple_vertex>& vertices, std::vector<std::uint32_t>& indices) const
        -> void {
        const auto& lines = node.v_computed_lines;
        for (std::size_t line_index = 0; line_index < lines.size(); ++line_index) {
            const wrapped_line& line = lines[line_index];

            float       cursor_x = node.computed_position.x;
            const float line_y   = node.computed_position.y + static_cast<float>(line_index) * node.text_style.glyph_height;

            for (std::uint32_t i = line.begin; i < line.end; ++i) {
                const unifont_atlas::glyph_info& info        = m_atlas.glyph(node.text[i]);
                const float                      glyph_width = node.text_style.glyph_height * info.advance;

                if (glyph_width > 0.0f) {
                    push_quad(
                        vertices,
                        indices,
                        glm::vec2{cursor_x, line_y},
                        glm::vec2{glyph_width, node.text_style.glyph_height},
                        node.computed_depth,
                        node.text_style.color,
                        info.uv_min,
                        info.uv_max);
                }
                cursor_x += glyph_width;
            }
        }
    }

    // `depth` is the node's computed_depth (see dom_node.hpp) written straight into each vertex's
    // Z — pipeline_simple's screen_to_clip projects it so a larger depth (deeper in the tree, or a
    // larger style.depth_offset) lands nearer in NDC and wins the GPU depth test, letting
    // overlapping nodes resolve correctly regardless of which of the two batches (background,
    // glyph) or which draw call within a batch happens to submit them first — see
    // renderer.hpp's screen_to_clip/depth-stencil-state comments for the exact mapping.
    static auto push_quad(std::vector<rendered_object_simple_vertex>& vertices,
                          std::vector<std::uint32_t>&                 indices,
                          glm::vec2                                   position,
                          glm::vec2                                   size,
                          float                                       depth,
                          glm::vec4                                   color,
                          glm::vec2                                   uv_min,
                          glm::vec2                                   uv_max) -> void {
        const auto base = static_cast<std::uint32_t>(vertices.size());
        vertices.push_back({
            .position = {position.x, position.y, depth},
            .color    = color,
            .texcoord = {uv_min.x, uv_min.y}
        });
        vertices.push_back({
            .position = {position.x + size.x, position.y, depth},
            .color    = color,
            .texcoord = {uv_max.x, uv_min.y}
        });
        vertices.push_back(
            {
                .position = {position.x + size.x, position.y + size.y, depth},
                .color    = color,
                .texcoord = {uv_max.x, uv_max.y}
        });
        vertices.push_back({
            .position = {position.x, position.y + size.y, depth},
            .color    = color,
            .texcoord = {uv_min.x, uv_max.y}
        });
        indices.insert(indices.end(), {base + 0, base + 1, base + 2, base + 0, base + 2, base + 3});
    }

    static auto queue_batch(render_scene&                                     scene,
                            frame_upload_ring&                                ring,
                            const std::vector<rendered_object_simple_vertex>& vertices,
                            const std::vector<std::uint32_t>&                 indices,
                            handle_bindless_texture                           texture) -> void {
        if (vertices.empty())
            return;

        const frame_upload_allocation vertex_alloc = ring.push_span<rendered_object_simple_vertex>(vertices);
        const frame_upload_allocation index_alloc  = ring.push_span<std::uint32_t>(indices);
        if (!vertex_alloc || !index_alloc)
            return; // ring exhausted this frame — drop this batch rather than draw garbage/stale data

        scene.queue_dynamic_simple_draw({
            .vertex_buffer = vertex_alloc.buffer,
            .vertex_offset = vertex_alloc.offset,
            .vertex_count  = static_cast<std::uint32_t>(vertices.size()),
            .index_buffer  = index_alloc.buffer,
            .index_offset  = index_alloc.offset,
            .index_count   = static_cast<std::uint32_t>(indices.size()),
            .texture       = texture,
        });
    }

    unifont_atlas           m_atlas;
    handle_bindless_texture m_atlas_texture;
    handle_bindless_texture m_white_texture;
};
