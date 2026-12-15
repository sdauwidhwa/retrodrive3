#pragma once

#include "graphics/cpu/text.hpp"
#include "graphics/render_scene.hpp"
#include "graphics/renderer.hpp"
#include "log/log.hpp"
#include "ui/canvas.hpp"
#include "ui/dom_node.hpp"
#include "ui/dom_text_layout.hpp"
#include <cmath>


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
    auto initialize(graphics::renderer& engine, const std::filesystem::path& unifont_path) -> void {
        m_warned_dom_glyph    = false;
        m_warned_canvas_glyph = false;
        m_atlas               = graphics::unifont_atlas::load(unifont_path);
        // Nearest-neighbor: same reasoning as the old ui_text_crude call site this replaces — a
        // monochrome bitmap font atlas has no business being blurred.
        m_atlas_texture       = engine.upload_simple_texture_blocking(m_atlas.width(), m_atlas.height(), m_atlas.pixels(), VK_FILTER_NEAREST);

        constexpr std::array<std::byte, 4> k_white_pixel{std::byte{255}, std::byte{255}, std::byte{255}, std::byte{255}};
        m_white_texture = engine.upload_simple_texture_blocking(1, 1, k_white_pixel);
    }

    auto atlas() const noexcept -> const graphics::unifont_atlas& {
        return m_atlas;
    }

    auto submit(const dom_tree&         tree,
                handle_dom_node         root,
                graphics::renderer&     engine,
                graphics::render_scene& scene,
                const ui_canvas*        p_canvas  = nullptr,
                const dom_tree*         p_overlay = nullptr) const -> void {
        perf_zone_cpu zone("ui:submit");
        scene.clear_dynamic_simple_draws();

        // Keep CPU storage across frames instead of reallocating dense timeline batches.
        auto& background_vertices = m_background_vertices;
        auto& background_indices  = m_background_indices;
        auto& glyph_vertices      = m_glyph_vertices;
        auto& glyph_indices       = m_glyph_indices;
        background_vertices.clear();
        background_indices.clear();
        glyph_vertices.clear();
        glyph_indices.clear();

        if (!p_canvas || !p_canvas->wz_replace_dom)
            collect(tree, root, background_vertices, background_indices, glyph_vertices, glyph_indices);
        if (p_overlay)
            collect(*p_overlay, p_overlay->root(), background_vertices, background_indices, glyph_vertices, glyph_indices);
        if (p_canvas)
            collect_canvas(*p_canvas, background_vertices, background_indices, glyph_vertices, glyph_indices);

        // Preflight before any allocations or draw references: growth is safe only after the
        // current frame slot's fence, and must retain every rectangle and clipped glyph.
        const VkDeviceSize required = (background_vertices.size() + glyph_vertices.size()) * sizeof(graphics::rendered_object_simple_vertex) +
                                      (background_indices.size() + glyph_indices.size()) * sizeof(std::uint32_t) + 128;
        auto&              ring     = engine.begin_frame_uploads(required);

        queue_batch(scene, ring, background_vertices, background_indices, m_white_texture);
        queue_batch(scene, ring, glyph_vertices, glyph_indices, m_atlas_texture);
    }

private:
    auto collect_canvas(const ui_canvas& canvas, std::vector<graphics::rendered_object_simple_vertex>& background_vertices, std::vector<std::uint32_t>& background_indices, std::vector<graphics::rendered_object_simple_vertex>& glyph_vertices, std::vector<std::uint32_t>& glyph_indices) const -> void {
        background_vertices.reserve(background_vertices.size() + canvas.rectangles.size() * 4);
        background_indices.reserve(background_indices.size() + canvas.rectangles.size() * 6);
        for (const auto& rectangle : canvas.rectangles) {
            push_quad(background_vertices, background_indices, rectangle.bounds.position, rectangle.bounds.size, rectangle.depth, rectangle.color, {0, 0}, {1, 1});
        }
        for (const auto& label : canvas.labels) {
            float cursor = label.bounds.position.x;
            for (const char32_t codepoint : label.text) {
                if (cursor >= label.bounds.position.x + label.bounds.size.x)
                    break;
                const auto&   glyph = m_atlas.glyph(codepoint);
                const float   width = label.height * glyph.advance;
                const ui_rect full{
                    {cursor, label.bounds.position.y},
                    {width,  label.height           }
                };
                if (width > 0) {
                    if (label.warn_fractional_glyphs)
                        warn_fractional_glyph(full, codepoint, "canvas", m_warned_canvas_glyph);
                    push_clipped(glyph_vertices, glyph_indices, full, label.bounds, label.depth, label.color, glyph.uv_min, glyph.uv_max);
                }
                cursor += width;
            }
        }
    }

    auto collect(const dom_tree&                                       tree,
                 handle_dom_node                                       handle,
                 std::vector<graphics::rendered_object_simple_vertex>& background_vertices,
                 std::vector<std::uint32_t>&                           background_indices,
                 std::vector<graphics::rendered_object_simple_vertex>& glyph_vertices,
                 std::vector<std::uint32_t>&                           glyph_indices,
                 ui_rect                                               clip = k_no_clip) const -> void {
        const dom_node* p_node = tree.get(handle);
        if (!p_node)
            return;
        if (p_node->style.wz_clip)
            clip = clip.intersect({p_node->computed_position, p_node->computed_size});
        if (clip.size.x <= 0 || clip.size.y <= 0)
            return;

        const bool      wz_highlighted = p_node->style.highlight_color.w > 0.0f && (p_node->wz_hovered || p_node->wz_focused);
        const glm::vec4 background     = wz_highlighted ? p_node->style.highlight_color : p_node->style.background_color;
        if (p_node->kind == dom_node_kind::box && background.w > 0.0f) {
            push_clipped(
                background_vertices,
                background_indices,
                {p_node->computed_position, p_node->computed_size},
                clip,
                p_node->computed_depth,
                p_node->wz_pressed ? glm::vec4{glm::vec3{background} * 0.6f, background.w} : background,
                glm::vec2{0.0f, 0.0f},
                glm::vec2{1.0f, 1.0f});
        }

        if (p_node->kind == dom_node_kind::text)
            emit_text(*p_node, clip, glyph_vertices, glyph_indices);

        for (handle_dom_node child : p_node->v_children)
            collect(tree, child, background_vertices, background_indices, glyph_vertices, glyph_indices, clip);
    }

    auto emit_text(const dom_node& node, ui_rect clip, std::vector<graphics::rendered_object_simple_vertex>& vertices, std::vector<std::uint32_t>& indices) const
        -> void {
        const auto& lines = node.v_computed_lines;
        for (std::size_t line_index = 0; line_index < lines.size(); ++line_index) {
            const wrapped_line& line = lines[line_index];

            float       cursor_x = node.computed_position.x;
            const float line_y   = node.computed_position.y + static_cast<float>(line_index) * node.text_style.glyph_height;

            // Text replaced after layout must not be read past its end.
            const auto end = std::min<std::size_t>(line.end, node.text.size());
            for (std::size_t i = line.begin; i < end; ++i) {
                const graphics::unifont_atlas::glyph_info& info        = m_atlas.glyph(node.text[i]);
                const float                                glyph_width = node.text_style.glyph_height * info.advance;

                if (glyph_width > 0.0f) {
                    if (node.text_style.warn_fractional_glyphs)
                        warn_fractional_glyph({
                                                  {cursor_x,    line_y                      },
                                                  {glyph_width, node.text_style.glyph_height}
                        },
                                              node.text[i],
                                              "DOM",
                                              m_warned_dom_glyph);
                    push_clipped(
                        vertices,
                        indices,
                        {
                            glm::vec2{cursor_x,    line_y                      },
                            glm::vec2{glyph_width, node.text_style.glyph_height}
                    },
                        clip,
                        node.computed_depth,
                        node.text_style.color,
                        info.uv_min,
                        info.uv_max);
                }
                cursor_x += glyph_width;
            }
        }
    }

    auto warn_fractional_glyph(ui_rect rect, char32_t codepoint, const char* path, bool& warned) const noexcept -> void {
        if (warned)
            return;
        const auto fractional = [](float value) { return std::abs(value - std::round(value)) > 0.001f; };
        if (!fractional(rect.position.x) && !fractional(rect.position.y) &&
            !fractional(rect.size.x) && !fractional(rect.size.y))
            return;
        warned = true;
        log_warn("Fractional bitmap glyph in {} text: U+{:04X}, origin ({}, {}), size {} x {} framebuffer pixels",
                 path,
                 static_cast<std::uint32_t>(codepoint),
                 rect.position.x,
                 rect.position.y,
                 rect.size.x,
                 rect.size.y);
    }

    static constexpr ui_rect k_no_clip{glm::vec2{-1e9f}, glm::vec2{2e9f}};

    // Cuts the quad to `clip`, cutting its texture coordinates by the same fractions.
    static auto push_clipped(std::vector<graphics::rendered_object_simple_vertex>& vertices,
                             std::vector<std::uint32_t>&                           indices,
                             ui_rect                                               full,
                             ui_rect                                               clip,
                             float                                                 depth,
                             glm::vec4                                             color,
                             glm::vec2                                             uv_min,
                             glm::vec2                                             uv_max) -> void {
        const auto clipped = full.intersect(clip);
        if (clipped.size.x <= 0 || clipped.size.y <= 0)
            return;
        const glm::vec2 uv_span = uv_max - uv_min;
        const glm::vec2 first   = (clipped.position - full.position) / full.size;
        const glm::vec2 last    = (clipped.position + clipped.size - full.position) / full.size;
        push_quad(vertices, indices, clipped.position, clipped.size, depth, color, uv_min + first * uv_span, uv_min + last * uv_span);
    }

    // `depth` is the node's computed_depth (see dom_node.hpp) written straight into each vertex's
    // Z — pipeline_simple's screen_to_clip projects it so a larger depth (deeper in the tree, or a
    // larger style.depth_offset) lands nearer in NDC and wins the GPU depth test, letting
    // overlapping nodes resolve correctly regardless of which of the two batches (background,
    // glyph) or which draw call within a batch happens to submit them first — see
    // renderer.hpp's screen_to_clip/depth-stencil-state comments for the exact mapping.
    static auto push_quad(std::vector<graphics::rendered_object_simple_vertex>& vertices,
                          std::vector<std::uint32_t>&                           indices,
                          glm::vec2                                             position,
                          glm::vec2                                             size,
                          float                                                 depth,
                          glm::vec4                                             color,
                          glm::vec2                                             uv_min,
                          glm::vec2                                             uv_max) -> void {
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

    static auto queue_batch(graphics::render_scene&                                     scene,
                            graphics::frame_upload_ring&                                ring,
                            const std::vector<graphics::rendered_object_simple_vertex>& vertices,
                            const std::vector<std::uint32_t>&                           indices,
                            handle_bindless_texture                                     texture) -> void {
        if (vertices.empty())
            return;

        const graphics::frame_upload_allocation vertex_alloc = ring.push_span<graphics::rendered_object_simple_vertex>(vertices);
        const graphics::frame_upload_allocation index_alloc  = ring.push_span<std::uint32_t>(indices);
        if (!vertex_alloc || !index_alloc)
            throw std::runtime_error("UI upload preflight underestimated batch size");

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

    graphics::unifont_atlas                                      m_atlas;
    handle_bindless_texture                                      m_atlas_texture;
    handle_bindless_texture                                      m_white_texture;
    mutable bool                                                 m_warned_dom_glyph{};
    mutable bool                                                 m_warned_canvas_glyph{};
    mutable std::vector<graphics::rendered_object_simple_vertex> m_background_vertices, m_glyph_vertices;
    mutable std::vector<std::uint32_t>                           m_background_indices, m_glyph_indices;
};
