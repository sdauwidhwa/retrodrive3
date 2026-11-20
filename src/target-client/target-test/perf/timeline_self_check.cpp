#include "input/input_state.hpp"
#include "log/log.hpp"
#include "perf/timeline.hpp"
#include "test_paths.hpp"
#include "ui/dom_interaction.hpp"
#include "ui/dom_render.hpp"

#include <cmath>

namespace {
auto require(bool condition, const char* message) -> void {
    if (!condition)
        throw std::runtime_error(message);
}
auto fixture() -> std::shared_ptr<perf_capture_snapshot> {
    using namespace std::chrono;
    auto capture             = std::make_shared<perf_capture_snapshot>();
    capture->capture_id      = 1001;
    capture->start           = steady_clock::time_point{seconds{1}};
    capture->end             = capture->start + milliseconds{100};
    capture->reports_written = true;
    capture->threads.push_back({0, "main", 0, {}});
    const auto event = [&](const char* name, double begin, double end, std::uint32_t parent = 0, zone_kind kind = zone_kind::cpu) {
        zone_event value{.name         = name,
                         .start        = capture->start + duration_cast<steady_clock::duration>(duration<double, std::milli>{begin}),
                         .end          = capture->start + duration_cast<steady_clock::duration>(duration<double, std::milli>{end}),
                         .kind         = kind,
                         .location     = std::source_location::current(),
                         .parent_event = parent};
        return value;
    };
    for (std::uint64_t frame = 0; frame < 6; ++frame) {
        const double begin  = static_cast<double>(frame) * 16;
        auto&        events = capture->threads[0].events;
        const auto   root   = static_cast<std::uint32_t>(events.size() + 1);
        events.push_back(event("frame", begin, begin + 15.5));
        events.push_back(event("gameplay_tick", begin + 0.2, begin + 2.3, root));
        events.push_back(event("terrain_loading", begin + 2.4, begin + 4.2, root));
        const auto render = static_cast<std::uint32_t>(events.size() + 1);
        events.push_back(event("render_tick", begin + 4.4, begin + 15, root));
        events.push_back(event("frame_fence_wait", begin + 4.4, begin + 4.9, render, zone_kind::cpu_wait));
        events.push_back(event("record_commands", begin + 5, begin + 11, render));
        events.push_back(event("gpu:frame", begin + 5, begin + 15, 0, zone_kind::gpu));
        events.push_back(event("gpu:gbuffer", begin + 6, begin + 10, 0, zone_kind::gpu));
        events.push_back(event("gpu:resolve", begin + 10, begin + 14, 0, zone_kind::gpu));
        for (std::size_t i = root - 1; i < events.size(); ++i)
            events[i].context = {.kind = perf_execution_kind::frame, .unit_id = frame + 1, .frame_id = frame + 1};
    }
    for (std::uint32_t worker = 0; worker < 3; ++worker) {
        perf_capture_snapshot::thread thread{worker + 1, "worker", 0, {}};
        for (int task = 0; task < 4; ++task) {
            const double begin = worker * 2.0 + task * 23.0;
            const auto   root  = static_cast<std::uint32_t>(thread.events.size() + 1);
            thread.events.push_back(event("terrain:chunk_task", begin, begin + 21));
            const auto generation = static_cast<std::uint32_t>(thread.events.size() + 1);
            thread.events.push_back(event("terrain:chunk_generate", begin + 0.3, begin + 20, root));
            thread.events.push_back(event("terrain:sdf_lattice", begin + 1, begin + 18, generation));
            thread.events.push_back(event("terrain:density", begin + 18, begin + 19.5, generation));
            thread.events.push_back(event("terrain:chunk_task", std::max(0.0, begin - 5), begin, 0, zone_kind::task_queue));
            for (std::size_t i = root - 1; i < thread.events.size(); ++i) {
                thread.events[i].context    = {.kind = perf_execution_kind::async_task, .unit_id = 100 + worker * 4 + task, .origin_kind = perf_execution_kind::frame, .origin_unit_id = 1};
                thread.events[i].attributes = {.lod = task + 2, .chunk_x = worker * 8, .chunk_y = task * 4, .chunk_z = -4, .revision = 42, .task_id = 100 + worker * 4 + task};
            }
        }
        capture->threads.push_back(std::move(thread));
    }
    for (const auto& thread : capture->threads)
        capture->event_count += thread.events.size();
    return capture;
}
} // namespace

auto run_perf_timeline_self_check() -> void {
    const auto    capture = fixture();
    perf_timeline timeline;
    timeline.set_capture(capture);
    timeline.m_visible = true;
    input_state     input;
    const glm::vec2 viewport{1280, 720};
    timeline.update(input, viewport);
    require(timeline.m_layout.size() == 5 && timeline.m_lanes.size() == 8, "CPU/GPU/queue lane separation failed");
    require(std::ranges::any_of(timeline.m_lanes, [](const auto& lane) { return lane.kind == 0 && lane.rows == 3; }), "CPU marked nesting rows missing");
    require(std::ranges::any_of(timeline.m_lanes, [](const auto& lane) { return lane.kind == 1 && lane.rows == 2; }), "GPU nested intervals overlap in one row");
    for (const auto& lane : timeline.m_lanes) {
        if (lane.kind != 1)
            continue;
        for (const auto& reference : lane.events)
            if (std::string_view{capture->threads[reference.thread].events[reference.event].name} == "gpu:frame")
                require(reference.row == 0, "GPU frame rows changed between submissions");
    }
    require(!timeline.m_hits.empty(), "timeline drew no event bars");
    const auto selected_hit = *std::ranges::find_if(timeline.m_hits, [&](const auto& hit) {
        return std::string_view{capture->threads[hit.event.thread].events[hit.event.event].name} == "terrain:sdf_lattice";
    });
    input.set_mouse_position(selected_hit.bounds.position + selected_hit.bounds.size * 0.5f);
    input.set_mouse_button(GLFW_MOUSE_BUTTON_LEFT, true);
    timeline.update(input, viewport);
    input.new_frame();
    input.set_mouse_button(GLFW_MOUSE_BUTTON_LEFT, false);
    timeline.update(input, viewport);
    require(timeline.m_selected && timeline.m_selected->event == selected_hit.event.event &&
                timeline.m_selected->thread == selected_hit.event.thread,
            "click selected the wrong scope");
    require(std::abs(timeline.m_selected->self_ms - 17.0) < 1e-6, "selected self time is wrong");
    require(std::ranges::any_of(timeline.canvas().labels, [](const auto& label) { return label.text.find(U"LOD 2") != std::u32string::npos; }), "selected chunk details not drawn");

    // Exercise the real atlas and batching path on the CPU; no Vulkan device is required.
    dom_render renderer;
    auto source_root = std::filesystem::path{__FILE__}.parent_path();
    while (!std::filesystem::exists(source_root / "assets/Unifont_Full_Map.png")) {
        const auto parent = source_root.parent_path();
        if (parent == source_root)
            throw std::runtime_error("timeline self-check could not locate the source assets");
        source_root = parent;
    }
    const auto asset = source_root / "assets/Unifont_Full_Map.png";
    renderer.m_atlas = unifont_atlas::load(asset);
    frame_upload_ring ring;
    ring.reset(VK_NULL_HANDLE, nullptr, 4u * 1024u * 1024u);
    std::vector<rendered_object_simple_vertex> backgrounds, glyphs;
    std::vector<std::uint32_t>                 background_indices, glyph_indices;
    renderer.collect_canvas(timeline.canvas(), backgrounds, background_indices, glyphs, glyph_indices);
    require(!backgrounds.empty() && !glyphs.empty(), "canvas batches were empty");
    const auto bytes = (backgrounds.size() + glyphs.size()) * sizeof(rendered_object_simple_vertex) +
                       (background_indices.size() + glyph_indices.size()) * sizeof(std::uint32_t);
    require(bytes < ring.capacity(), "timeline exceeded frame upload capacity");

    // Render those exact batches with their atlas UVs into a layout preview. This is a software
    // check of the native UI geometry, not a claim that a Vulkan swapchain was exercised.
    constexpr int                            width = 1280, height = 720;
    std::vector<std::array<std::uint8_t, 3>> pixels(width * height);
    std::vector<float>                       depth(width * height, -10000);
    const auto                               raster = [&](const auto& vertices, bool text) {
        for (std::size_t i = 0; i + 3 < vertices.size(); i += 4) {
            const auto& first = vertices[i];
            const auto& last  = vertices[i + 2];
            const float w = last.position.x - first.position.x, h = last.position.y - first.position.y;
            if (!(w > 0 && h > 0))
                continue;
            const int x0 = std::clamp(static_cast<int>(std::floor(first.position.x)), 0, width);
            const int x1 = std::clamp(static_cast<int>(std::ceil(last.position.x)), 0, width);
            const int y0 = std::clamp(static_cast<int>(std::floor(first.position.y)), 0, height);
            const int y1 = std::clamp(static_cast<int>(std::ceil(last.position.y)), 0, height);
            for (int y = y0; y < y1; ++y)
                for (int x = x0; x < x1; ++x) {
                    if (x + 0.5f < first.position.x || x + 0.5f >= last.position.x || y + 0.5f < first.position.y || y + 0.5f >= last.position.y)
                        continue;
                    const auto index = static_cast<std::size_t>(y * width + x);
                    if (first.position.z <= depth[index])
                        continue;
                    float alpha = first.color.w;
                    if (text) {
                        const glm::vec2 fraction{(x + 0.5f - first.position.x) / w, (y + 0.5f - first.position.y) / h};
                        const glm::vec2 uv  = first.texcoord + fraction * (last.texcoord - first.texcoord);
                        const auto      tx  = std::min(renderer.m_atlas.width() - 1, static_cast<std::uint32_t>(std::max(0.0f, uv.x) * renderer.m_atlas.width()));
                        const auto      ty  = std::min(renderer.m_atlas.height() - 1, static_cast<std::uint32_t>(std::max(0.0f, uv.y) * renderer.m_atlas.height()));
                        alpha              *= std::to_integer<unsigned char>(renderer.m_atlas.pixels()[(ty * renderer.m_atlas.width() + tx) * 4 + 3]) / 255.0f;
                    }
                    for (int channel = 0; channel < 3; ++channel)
                        pixels[index][channel] = static_cast<std::uint8_t>(std::clamp(first.color[channel] * 255.0f * alpha + pixels[index][channel] * (1 - alpha), 0.0f, 255.0f));
                    depth[index] = first.position.z;
                }
        }
    };
    raster(backgrounds, false);
    raster(glyphs, true);
    std::ofstream preview(test_output_path("perf_timeline_preview.ppm"), std::ios::binary | std::ios::trunc);
    preview << "P6\n1280 720\n255\n";
    preview.write(reinterpret_cast<const char*>(pixels.data()), static_cast<std::streamsize>(pixels.size() * 3));
    preview.close();
    require(preview.good(), "timeline preview could not be written");

    ui_canvas clipped;
    clipped.text({
                     {0, 0},
                     {3, 5}
    },
                 "A",
                 16);
    backgrounds.clear();
    background_indices.clear();
    glyphs.clear();
    glyph_indices.clear();
    renderer.collect_canvas(clipped, backgrounds, background_indices, glyphs, glyph_indices);
    require(glyphs.size() == 4 && glyphs[2].position.x <= 3 && glyphs[2].position.y <= 5, "glyph quad escaped its clip rectangle");
    ui_canvas unicode;
    unicode.text({
                     {0,   0 },
                     {200, 20}
    },
                 "A\xe4\xb8\xad",
                 16);
    require(unicode.labels[0].text == U"A\u4e2d", "canvas corrupted UTF-8 labels");

    input.new_frame();
    input.set_mouse_position(timeline.m_plot.position + timeline.m_plot.size * 0.5f);
    const auto span   = timeline.m_span_ms;
    const auto anchor = timeline.m_begin_ms + span * 0.5;
    input.add_scroll_delta({0, 2});
    timeline.update(input, viewport);
    require(timeline.m_span_ms < span && std::abs(timeline.m_begin_ms + timeline.m_span_ms * 0.5 - anchor) < 1e-5, "zoom did not preserve the cursor time");
    for (const auto& hit : timeline.m_hits) {
        require(hit.bounds.position.x >= timeline.m_plot.position.x && hit.bounds.position.y >= timeline.m_plot.position.y &&
                    hit.bounds.position.x + hit.bounds.size.x <= timeline.m_plot.position.x + timeline.m_plot.size.x + 0.01f &&
                    hit.bounds.position.y + hit.bounds.size.y <= timeline.m_plot.position.y + timeline.m_plot.size.y + 0.01f,
                "event bar escaped the timeline viewport");
    }
    input.new_frame();
    const auto before_pan = timeline.m_begin_ms;
    input.set_mouse_button(GLFW_MOUSE_BUTTON_LEFT, true);
    timeline.update(input, viewport);
    input.new_frame();
    input.set_mouse_position(input.mouse_position() - glm::vec2{130, 0});
    timeline.update(input, viewport);
    require(timeline.m_begin_ms > before_pan, "drag failed to pan the view");
    input.new_frame();
    input.set_mouse_button(GLFW_MOUSE_BUTTON_LEFT, false);
    timeline.update(input, viewport);
    require(timeline.m_selected && timeline.m_selected->event == selected_hit.event.event, "panning changed selection");
    input.new_frame();
    input.set_key(GLFW_KEY_HOME, true);
    timeline.update(input, viewport);
    require(timeline.m_begin_ms == 0 && timeline.m_span_ms == timeline.m_total_ms, "Home did not fit capture");
    input.new_frame();
    input.set_key(GLFW_KEY_HOME, false);
    input.set_key(GLFW_KEY_C, true);
    timeline.update(input, viewport);
    require(std::ranges::none_of(timeline.m_layout, [&](const auto& group) { return timeline.m_lanes[group.index].kind == 0; }), "CPU filter failed");
    input.new_frame();
    input.set_key(GLFW_KEY_C, false);
    input.set_key(GLFW_KEY_Q, true);
    timeline.update(input, viewport);
    require(std::ranges::any_of(timeline.m_layout, [&](const auto& group) { return timeline.m_lanes[group.index].kind == 2; }), "queue filter failed");

    timeline.set_capture(capture);
    timeline.m_show_cpu   = true;
    timeline.m_show_gpu   = true;
    timeline.m_show_queue = false;
    input.clear_all();
    timeline.update(input, viewport);
    const auto height_before = timeline.m_content_height;
    input.set_mouse_position({12, timeline.m_plot.position.y + 5});
    input.set_mouse_button(GLFW_MOUSE_BUTTON_LEFT, true);
    timeline.update(input, viewport);
    require(timeline.m_lanes.front().collapsed && timeline.m_content_height < height_before, "lane collapse failed");
    input.new_frame();
    input.set_mouse_button(GLFW_MOUSE_BUTTON_LEFT, false);
    timeline.update(input, viewport);
    input.new_frame();
    input.set_mouse_button(GLFW_MOUSE_BUTTON_LEFT, true);
    timeline.update(input, viewport);
    require(!timeline.m_lanes.front().collapsed, "lane expansion failed");
    input.clear_all();
    input.set_mouse_position({40, 55});
    input.set_mouse_button(GLFW_MOUSE_BUTTON_LEFT, true);
    require(timeline.update(input, viewport) == perf_timeline::action::start_capture, "native Record button did not request a global capture");

    // Depth is a display filter over marked parents, including captures deeper than four levels.
    auto deep = std::make_shared<perf_capture_snapshot>(*capture);
    deep->threads.resize(1);
    auto& deep_events = deep->threads.front().events;
    deep_events.clear();
    for (std::uint32_t level = 0; level < 16; ++level)
        deep_events.push_back({.name = "nested", .start = deep->start, .end = deep->end, .parent_event = level});
    deep_events.push_back({.name = "gpu", .start = deep->start, .end = deep->end, .kind = zone_kind::gpu});
    deep->event_count = deep_events.size();
    timeline.set_capture(deep);
    input.clear_all();
    timeline.update(input, viewport);
    require(timeline.m_max_depth == 16 && timeline.visible_rows(timeline.m_lanes.front()) == 16, "deep capture was capped by default");
    const auto depth_click = [&](std::size_t button) {
        input.clear_all();
        input.set_mouse_position(timeline.m_buttons[button].bounds.position + timeline.m_buttons[button].bounds.size * 0.5f);
        input.set_mouse_button(GLFW_MOUSE_BUTTON_LEFT, true);
        timeline.update(input, viewport);
    };
    for (int i = 0; i < 12; ++i)
        depth_click(7);
    require(timeline.m_depth_limit == 4 && timeline.visible_rows(timeline.m_lanes.front()) == 4, "depth minus did not limit CPU lane height");
    require(std::ranges::all_of(timeline.m_hits, [](const auto& hit) { return hit.event.row < 4; }), "hidden deep scopes remained clickable");
    require(std::ranges::any_of(timeline.m_hits, [&](const auto& hit) { return deep_events[hit.event.event].kind == zone_kind::gpu; }), "CPU depth limit hid GPU lane");
    require(deep_events.size() == 17 && timeline.m_lanes.front().events.size() == 16 && timeline.m_lanes.front().events.front().self_ms == 0,
            "depth filter changed capture data or self time");
    depth_click(8);
    require(timeline.m_depth_limit == 5 && std::ranges::any_of(timeline.m_hits, [](const auto& hit) { return hit.event.row == 4; }), "depth plus did not reveal the next level");
    depth_click(9);
    require(timeline.m_depth_limit == 0 && timeline.visible_rows(timeline.m_lanes.front()) == 16, "All did not restore full depth");
    for (int i = 0; i < 20; ++i)
        depth_click(7);
    require(timeline.m_depth_limit == 1, "depth minus went below one marked level");
    for (int i = 0; i < 15; ++i)
        depth_click(8);
    require(timeline.m_depth_limit == 0, "depth plus did not restore All at maximum depth");

    auto tall = std::make_shared<perf_capture_snapshot>(*capture);
    tall->threads.clear();
    for (std::uint32_t thread = 0; thread < 40; ++thread)
        tall->threads.push_back({thread, "worker", 0, {{.name = "work", .start = tall->start, .end = tall->end}}});
    timeline.set_capture(tall);
    input.clear_all();
    timeline.update(input, viewport);
    input.set_mouse_position(timeline.m_plot.position + glm::vec2{200, 100});
    input.set_key(GLFW_KEY_LEFT_SHIFT, true);
    input.add_scroll_delta({0, -3});
    timeline.update(input, viewport);
    require(timeline.m_scroll > 0 && timeline.m_scroll < timeline.m_content_height, "vertical lane scrolling failed");
    input.new_frame();
    input.set_key(GLFW_KEY_LEFT_SHIFT, false);
    input.set_mouse_position(timeline.m_scrollbar.position + glm::vec2{3, timeline.m_scrollbar.size.y - 2});
    input.set_mouse_button(GLFW_MOUSE_BUTTON_LEFT, true);
    timeline.update(input, viewport);
    require(timeline.m_scroll > (timeline.m_content_height - timeline.m_plot.size.y) * 0.95f, "vertical scrollbar failed");

    dom_tree tree;
    tree.set_root(tree.create_box());
    auto* root          = tree.get(tree.root());
    root->computed_size = {100, 40};
    int clicks          = 0;
    root->on_click      = [&] { ++clicks; };
    dom_interaction_state interaction;
    input_state           menu_input;
    menu_input.set_mouse_position({5, 5});
    menu_input.set_mouse_button(GLFW_MOUSE_BUTTON_LEFT, true);
    const auto actions = make_default_ui_action_map();
    interaction.update(tree, tree.root(), menu_input, actions);
    require(root->wz_pressed, "test menu press did not arm");
    interaction.reset(tree);
    menu_input.new_frame();
    menu_input.set_mouse_button(GLFW_MOUSE_BUTTON_LEFT, false);
    interaction.update(tree, tree.root(), menu_input, actions);
    require(clicks == 0 && !root->wz_pressed, "closing the modal inspector clicked the menu below it");

    ui_canvas crowded;
    for (int i = 0; i < 20000; ++i)
        crowded.fill({
                         {0, 0},
                         {2, 2}
        },
                     {1, 1, 1, 1});
    for (int i = 0; i < 400; ++i)
        crowded.text({
                         {0,    0 },
                         {1000, 20}
        },
                     std::string(200, 'A'),
                     16);
    backgrounds.clear();
    background_indices.clear();
    glyphs.clear();
    glyph_indices.clear();
    renderer.collect_canvas(crowded, backgrounds, background_indices, glyphs, glyph_indices);
    require(backgrounds.size() == crowded.rectangles.size() * 4 && glyphs.size() == 400 * 125 * 4,
            "large canvas silently dropped rectangles or readable glyphs");
    require((backgrounds.size() + glyphs.size()) * sizeof(rendered_object_simple_vertex) +
                    (background_indices.size() + glyph_indices.size()) * sizeof(std::uint32_t) >
                ring.capacity(),
            "large canvas did not exceed the former fixed upload capacity");

    // More than 4,000 independently visible bars and 240 readable labels must all survive,
    // including the last lane, and remain selectable. Geometry is bounded by screen pixels.
    auto wide = std::make_shared<perf_capture_snapshot>(*capture);
    wide->threads.resize(1);
    wide->threads[0].events.clear();
    auto& wide_events = wide->threads[0].events;
    for (int segment = 0; segment < 50; ++segment)
        for (std::uint32_t level = 0; level < 90; ++level)
            wide_events.push_back({.name         = "visible_scope",
                                   .start        = wide->start + std::chrono::milliseconds{segment * 2},
                                   .end          = wide->start + std::chrono::milliseconds{segment * 2 + 2},
                                   .parent_event = level ? static_cast<std::uint32_t>(wide_events.size()) : 0});
    wide->event_count = wide_events.size();
    timeline.set_capture(wide);
    timeline.m_depth_limit = 0;
    input.clear_all();
    const glm::vec2 large_viewport{4096, 2400};
    timeline.update(input, large_viewport);
    require(timeline.m_hits.size() == wide_events.size(), "visible events were truncated by a fixed count cap");
    require(std::ranges::count_if(timeline.canvas().labels, [](const auto& label) { return label.text == U"visible_scope"; }) == 4500,
            "readable event labels were truncated by a fixed count cap");
    const auto last_hit = *std::ranges::find_if(timeline.m_hits, [&](const auto& hit) { return hit.event.event == wide_events.size() - 1; });
    input.set_mouse_position(last_hit.bounds.position + last_hit.bounds.size * 0.5f);
    input.set_mouse_button(GLFW_MOUSE_BUTTON_LEFT, true);
    timeline.update(input, large_viewport);
    input.new_frame();
    input.set_mouse_button(GLFW_MOUSE_BUTTON_LEFT, false);
    timeline.update(input, large_viewport);
    require(timeline.m_selected && timeline.m_selected->event == wide_events.size() - 1, "event beyond the former cap was not selectable");

    // Many tiny events should be coalesced into screen pixels rather than creating unbounded UI.
    auto dense = std::make_shared<perf_capture_snapshot>(*capture);
    dense->threads.resize(1);
    dense->threads[0].events.clear();
    dense->threads[0].events.push_back({.name = "long_parent", .start = dense->start, .end = dense->end});
    for (int i = 0; i < 200000; ++i) {
        zone_event event{.name = "tiny_scope", .start = dense->start + std::chrono::nanoseconds{i * 500}, .end = dense->start + std::chrono::nanoseconds{i * 500 + 400}};
        event.parent_event = 1;
        dense->threads[0].events.push_back(event);
    }
    dense->event_count = dense->threads[0].events.size();
    timeline.set_capture(dense);
    timeline.m_show_cpu = true;
    input.clear_all();
    timeline.update(input, viewport);
    require(timeline.m_hits.size() <= static_cast<std::size_t>(std::ceil(timeline.m_plot.size.x)) + 2 && timeline.m_coalesced > 190000,
            "dense timeline did not merge subpixel scopes");
    require(timeline.m_visited < 2500, "fit view scanned scopes instead of skipping covered pixels");
    const auto builds       = timeline.m_lane_builds;
    const auto cached_start = std::chrono::steady_clock::now();
    for (int frame = 0; frame < 60; ++frame) {
        input.set_mouse_position(timeline.m_plot.position + glm::vec2{10 + frame * 3, 30});
        timeline.update(input, viewport);
    }
    const auto cached_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - cached_start).count() / 60;
    require(timeline.m_lane_builds == builds, "hovering rebuilt cached lane geometry");
    timeline.m_span_ms   = 50;
    const auto pan_start = std::chrono::steady_clock::now();
    for (int frame = 0; frame < 60; ++frame) {
        timeline.m_begin_ms = frame * 0.4;
        timeline.update(input, viewport);
        require(timeline.m_visited < 2500, "panning scanned scopes instead of skipping covered pixels");
    }
    const auto    pan_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - pan_start).count() / 60;
    std::ofstream benchmark(test_output_path("perf_timeline_benchmark.csv"), std::ios::trunc);
    benchmark << "events,cached_update_ms,pan_update_ms,visited_per_pan,visible_bars\n"
              << dense->threads[0].events.size() << ',' << cached_ms << ',' << pan_ms << ',' << timeline.m_visited << ',' << timeline.m_hits.size() << '\n';
    timeline.m_begin_ms = 99.8;
    timeline.m_span_ms  = 0.1;
    timeline.update(input, viewport);
    require(timeline.m_visited <= 205 && timeline.m_hits.size() > 190, "late zoom scanned offscreen scopes or lost visible children");
    // A selected event stays highlighted when zooming out merges its pixel with a neighbor.
    timeline.m_selected = timeline.m_hits.back().event;
    const auto selected = *timeline.m_selected;
    timeline.fit();
    timeline.update(input, viewport);
    require(timeline.m_selected && timeline.m_selected->event == selected.event &&
                std::ranges::any_of(timeline.canvas().rectangles, [](const auto& rectangle) { return rectangle.depth == 395; }),
            "zooming out lost the selected subpixel event");
    timeline.update(input, {250, 120});
    require(timeline.canvas().rectangles.size() == 1, "small viewport did not use its compact fallback");
    timeline.set_capture(capture);
    input.set_key(GLFW_KEY_ESCAPE, true);
    timeline.update(input, viewport);
    require(!timeline.wz_visible() && timeline.canvas().rectangles.empty(), "Escape did not close the modal timeline");
    log_info("timeline self-check: lanes, nesting, selection, metadata, pan/zoom, filters, dense culling, clipping, UTF-8, and native UI batches passed");
}
