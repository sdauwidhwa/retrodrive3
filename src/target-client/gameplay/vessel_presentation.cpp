#include "gameplay/gameplay_world_rendering.hpp"
#include "graphics/asset_manager.hpp"
#include "graphics/cpu/gltf.hpp"
#include "graphics/cpu/mesh.hpp"
#include "graphics/renderer.hpp"
#include "log/log.hpp"
#include "perf/zone_marker.hpp"
#include <fmt/std.h>

namespace {
auto pieces_mesh(std::span<const convex_piece> pieces) -> graphics::cpu_mesh {
    size_t count{};
    for (const auto& hull : pieces)
        for (const auto& face : hull.faces)
            count += face.size();
    graphics::cpu_mesh mesh;
    mesh.vertices().resize(count);
    auto     points   = mesh.vertices().enable_positions();
    auto     normals  = mesh.vertices().enable_normals();
    auto     tangents = mesh.vertices().enable_tangents();
    auto     uv       = mesh.vertices().enable_texcoords0();
    uint32_t index{};
    for (const auto& hull : pieces) {
        for (const auto& face : hull.faces) {
            const auto  first   = index;
            const auto& p       = hull.vertices;
            const auto  tangent = glm::normalize(p[face[1]] - p[face[0]]);
            const auto  normal  = glm::normalize(glm::cross(tangent, p[face[2]] - p[face[0]]));
            for (auto v : face) {
                points[index]   = p[v];
                normals[index]  = normal;
                tangents[index] = {tangent, 1};
                uv[index++]     = {glm::dot(tangent, p[v]), glm::dot(glm::cross(normal, tangent), p[v])};
            }
            for (uint32_t i = first + 2; i < index; ++i)
                mesh.indices().push_triangle(first, i - 1, i);
        }
    }
    return mesh;
}

auto box_piece(glm::vec3 center, glm::vec3 half) -> convex_piece {
    convex_piece box;
    for (unsigned i = 0; i < 8; ++i)
        box.vertices.push_back(center + half * glm::vec3{i & 1 ? 1 : -1, i & 2 ? 1 : -1, i & 4 ? 1 : -1});
    box.faces = {
        {0, 4, 6, 2},
        {1, 3, 7, 5},
        {0, 1, 5, 4},
        {2, 6, 7, 3},
        {0, 2, 3, 1},
        {4, 5, 7, 6}
    };
    return box;
}

// Capsule centre at the origin, feet at -0.9 m, facing +Z. The visor marks the front.
constexpr std::array<glm::vec3, 2> k_shoulders{
    glm::vec3{0.29f,  0.56f, 0},
    glm::vec3{-0.29f, 0.56f, 0}
};
auto character_walker_mesh() -> graphics::cpu_mesh {
    const std::array pieces{
        box_piece({0.11f, -0.48f, 0}, {0.085f, 0.42f, 0.09f}),
        box_piece({-0.11f, -0.48f, 0}, {0.085f, 0.42f, 0.09f}),
        box_piece({0, -0.02f, 0}, {0.2f, 0.1f, 0.12f}),
        box_piece({0, 0.34f, 0}, {0.23f, 0.28f, 0.13f}),
        box_piece({0, 0.76f, 0}, {0.11f, 0.12f, 0.12f}),
        box_piece({0, 0.78f, 0.12f}, {0.09f, 0.04f, 0.03f}),
    };
    return pieces_mesh(pieces);
}
auto shortest_arc(glm::vec3 from, glm::vec3 to) -> glm::quat {
    const float d = glm::dot(from, to);
    if (d < -0.9999f)
        return glm::angleAxis(glm::pi<float>(), glm::vec3{1, 0, 0});
    const auto c = glm::cross(from, to);
    return glm::normalize(glm::quat{1 + d, c.x, c.y, c.z});
}
// Hangs from the shoulder along -Y.
auto character_walker_arm_mesh() -> graphics::cpu_mesh {
    const std::array pieces{box_piece({0, -0.3f, 0}, {0.055f, 0.3f, 0.06f}), box_piece({0, -0.64f, 0}, {0.045f, 0.06f, 0.045f})};
    return pieces_mesh(pieces);
}

// Straps around the box show how it turns.
auto cargo_crate_mesh() -> graphics::cpu_mesh {
    constexpr float  h = k_cargo_crate_half_extent;
    const std::array pieces{box_piece({}, glm::vec3{h}), box_piece({0, 0, -h / 2}, {h + 0.01f, h + 0.01f, 0.05f}), box_piece({0, 0, h / 2}, {h + 0.01f, h + 0.01f, 0.05f})};
    return pieces_mesh(pieces);
}

auto create_rendered(graphics::render_scene& scene, handle_mesh_asset mesh, handle_primary_pbr_material material) -> handle_rendered_object_primary {
    return scene.create_primary({
        .simple_mesh = {.mesh = mesh, .mesh_state = graphics::render_asset_state::ready},
        .simple_pbr  = {.material = {.handle = material, .state = graphics::render_asset_state::ready}},
    });
}

// The scene keeps a destroyed object for a few frames until the GPU is done with it; hide it now.
auto destroy_rendered(graphics::render_scene& scene, handle_rendered_object_primary& handle) -> void {
    if (auto* p_object = scene.get(handle)) {
        p_object->wz_visible = false;
        scene.destroy(handle);
    }
    handle = {};
}

auto place_rendered(graphics::render_scene& scene, handle_rendered_object_primary handle, const glm::dvec3& world_anchor, const glm::mat4& local_to_anchor) -> void {
    if (auto* p_object = scene.get(handle)) {
        p_object->world_anchor    = world_anchor;
        p_object->local_to_anchor = local_to_anchor;
    }
}

auto pose_matrix(glm::vec3 translation, glm::quat rotation) -> glm::mat4 {
    glm::mat4 result = glm::mat4_cast(rotation);
    result[3]        = glm::vec4{translation, 1.0f};
    return result;
}

auto destroy_vessel_visual(graphics::render_scene& scene, gameplay_world_rendering::vessel_visual& visual) -> void {
    for (auto& part : visual.parts)
        destroy_rendered(scene, part.render);
    visual.parts.clear();
}

auto destroy_character_walker_visual(graphics::render_scene& scene, gameplay_world_rendering::character_walker_visual& visual) -> void {
    destroy_rendered(scene, visual.body);
    for (auto& arm : visual.arms)
        destroy_rendered(scene, arm);
}

auto sync_cargo_crate_visuals(gameplay_world_rendering& rendering, const gameplay_world_frame& frame, graphics::renderer& engine, graphics::render_scene& scene) -> void {
    if (!frame.cargo_crates.empty() && !rendering.cargo_crate_mesh) {
        graphics::asset_manager assets(engine);
        rendering.cargo_crate_mesh     = assets.upload_mesh(cargo_crate_mesh());
        rendering.cargo_crate_material = assets.upload_solid_material({.62f, .42f, .22f, 1}, 0, .8f);
    }
    std::erase_if(rendering.cargo_crate_visuals, [&](auto& item) {
        if (std::ranges::find(frame.cargo_crates, item.first, &cargo_crate_state::id) != frame.cargo_crates.end())
            return false;
        destroy_rendered(scene, item.second);
        return true;
    });
    for (const auto& crate : frame.cargo_crates) {
        auto& render = rendering.cargo_crate_visuals[crate.id];
        if (!render)
            render = create_rendered(scene, rendering.cargo_crate_mesh, rendering.cargo_crate_material);
        place_rendered(scene, render, crate.position, glm::mat4_cast(crate.rotation));
    }
}

auto deposit_model_file(deposit_resource resource, deposit_class kind) -> std::string {
    return fmt::format("{}_{}.gltf", resource == deposit_resource::coal ? "coal" : "white_metal", kind == deposit_class::core ? "core" : "deposit");
}

auto deposit_model_of(gameplay_world_rendering& rendering, const deposit& value, graphics::renderer& engine) -> const gameplay_world_rendering::deposit_model& {
    auto& model = rendering.deposit_models[std::to_underlying(value.resource) * std::to_underlying(deposit_class::count) + std::to_underlying(value.id.kind)];
    if (model.wz_loaded)
        return model;
    model.wz_loaded = true;
    if (rendering.deposit_asset_directory.empty())
        return model;
    const auto path = rendering.deposit_asset_directory / deposit_model_file(value.resource, value.id.kind);
    try {
        const auto              scene = graphics::load_gltf_scene(path);
        graphics::asset_manager assets(engine);
        for (const auto& primitive : scene.primitives) {
            const auto look = primitive.material >= 0 ? scene.materials.at(static_cast<size_t>(primitive.material)) : graphics::cpu_gltf_material{};
            model.pieces.emplace_back(engine.upload_primary_mesh_blocking(primitive.vertices, primitive.indices), assets.upload_solid_material(look.base_color_factor, look.metallic_factor, look.roughness_factor));
        }
    } catch (const std::exception& error) {
        log_warn("deposit model {}: {}", path, error.what());
    }
    return model;
}

auto sync_deposit_visuals(gameplay_world_rendering& rendering, const gameplay_world_frame& frame, graphics::renderer& engine, graphics::render_scene& scene) -> void {
    std::erase_if(rendering.deposit_visuals, [&](auto& item) {
        if (std::ranges::contains(frame.deposits, item.first, [](const displayed_deposit& shown) { return shown.value.id; }))
            return false;
        for (auto& render : item.second)
            destroy_rendered(scene, render);
        return true;
    });
    for (const auto& shown : frame.deposits) {
        auto& renders = rendering.deposit_visuals[shown.value.id];
        if (renders.empty())
            for (const auto& [mesh, material] : deposit_model_of(rendering, shown.value, engine).pieces)
                renders.push_back(create_rendered(scene, mesh, material));
        const auto pose = glm::scale(glm::mat4_cast(shown.value.rotation), glm::vec3{deposit_display_radius(shown)});
        for (const auto render : renders)
            place_rendered(scene, render, shown.value.center, pose);
    }
}

auto sync_character_walker_visuals(gameplay_world_rendering& rendering, const gameplay_world_frame& frame, graphics::renderer& engine, graphics::render_scene& scene) -> void {
    if (!frame.character_walkers.empty() && !rendering.character_walker_mesh) {
        graphics::asset_manager assets(engine);
        rendering.character_walker_mesh     = assets.upload_mesh(character_walker_mesh());
        rendering.character_walker_arm_mesh = assets.upload_mesh(character_walker_arm_mesh());
        rendering.character_walker_material = assets.upload_solid_material({.92f, .82f, .25f, 1}, 0, .6f);
    }
    const auto hidden = [&](character_walker_id id) { return frame.focus.mode == player_game_control_mode::walker && frame.focus.character == id && !frame.wz_camera_detached; };
    std::erase_if(rendering.character_walker_visuals, [&](auto& item) {
        if (!hidden(item.first) && std::ranges::find(frame.character_walkers, item.first, &character_walker_state::id) != frame.character_walkers.end())
            return false;
        destroy_character_walker_visual(scene, item.second);
        return true;
    });
    for (const auto& walker : frame.character_walkers) {
        if (hidden(walker.id))
            continue;
        auto& visual = rendering.character_walker_visuals[walker.id];
        if (!visual.body) {
            visual.body = create_rendered(scene, rendering.character_walker_mesh, rendering.character_walker_material);
            for (auto& arm : visual.arms)
                arm = create_rendered(scene, rendering.character_walker_arm_mesh, rendering.character_walker_material);
        }
        // On a station the body turns to the handle and both arms reach for it; this stands in for
        // animation until the renderer has skinning.
        auto                     rotation = walker.reference * walker.stance;
        std::optional<glm::vec3> handle;
        if (const auto station = displayed_station(frame.vessels, walker))
            if (const auto local = station_position(*station->second))
                handle = glm::vec3{station->first->position + glm::dvec3{station->first->rotation * *local} - walker.position};
        if (handle) {
            const auto flat = glm::conjugate(walker.reference) * *handle;
            rotation        = walker.reference * glm::angleAxis(std::atan2(flat.x, flat.z), glm::vec3{0, 1, 0});
        }
        const glm::mat4 body_to_anchor = glm::mat4_cast(rotation);
        place_rendered(scene, visual.body, walker.position, body_to_anchor);
        for (size_t side = 0; side < visual.arms.size(); ++side) {
            auto arm = glm::angleAxis(side ? -0.08f : 0.08f, glm::vec3{0, 0, 1});
            if (handle) {
                const auto reach = glm::conjugate(rotation) * *handle - k_shoulders[side];
                if (glm::length(reach) > 1e-3f)
                    arm = shortest_arc(glm::vec3{0, -1, 0}, glm::normalize(reach));
            }
            place_rendered(scene, visual.arms[side], walker.position, body_to_anchor * pose_matrix(k_shoulders[side], arm));
        }
    }
}

auto sync_vessel_visuals(gameplay_world_rendering& rendering, const gameplay_world_frame& frame, graphics::renderer& engine, graphics::render_scene& scene) -> void {
    if (!frame.vessels.empty() && !rendering.part_meshes.front()) {
        graphics::asset_manager assets(engine);
        for (size_t i = 0; i < rendering.part_meshes.size(); ++i)
            rendering.part_meshes[i] = assets.upload_mesh(pieces_mesh(part_definition(static_cast<part_kind>(i)).pieces));
        // Colour, metalness and roughness per part kind, in enumeration order.
        constexpr std::array<std::tuple<glm::vec4, float, float>, static_cast<size_t>(part_kind::count)> looks{
            {
             {{0.22f, .45f, .69f, 1}, .45f, .48f},
             {{.96f, .38f, .08f, 1}, .55f, .38f},
             {{.70f, .68f, .62f, 1}, .10f, .70f},
             {{.58f, .58f, .56f, 1}, .20f, .60f},
             {{.46f, .48f, .52f, 1}, .70f, .40f},
             {{.30f, .36f, .32f, 1}, .60f, .45f},
             {{.85f, .80f, .66f, 1}, .05f, .65f},
             {{.62f, .34f, .20f, 1}, .80f, .35f},
             {{.88f, .86f, .80f, 1}, 0, .85f},
             {{.93f, .72f, .16f, 1}, .65f, .40f},
             }
        };
        for (size_t i = 0; i < looks.size(); ++i) {
            const auto& [color, metalness, roughness] = looks[i];
            rendering.part_materials[i]               = assets.upload_solid_material(color, metalness, roughness);
        }
        rendering.valid_preview_material   = assets.upload_solid_material({.18f, .92f, .54f, 1}, 0, .65f);
        rendering.invalid_preview_material = assets.upload_solid_material({.94f, .12f, .18f, 1}, 0, .65f);
    }
    std::erase_if(rendering.vessel_visuals, [&](auto& item) {
        if (std::ranges::find(frame.vessels, item.first, &vessel_state::id) != frame.vessels.end())
            return false;
        destroy_vessel_visual(scene, item.second);
        return true;
    });
    bool wz_show_preview = false;
    for (const auto& vessel : frame.vessels) {
        auto& visual = rendering.vessel_visuals[vessel.id];
        if (visual.layout_revision != vessel.layout_revision) {
            destroy_vessel_visual(scene, visual);
            for (const auto& part : vessel.group->parts) {
                const auto kind = static_cast<size_t>(part.kind);
                visual.parts.push_back({
                    .render         = create_rendered(scene, rendering.part_meshes[kind], rendering.part_materials[kind]),
                    .part_to_vessel = pose_matrix(part.position, part.rotation),
                });
            }
            visual.layout_revision = vessel.layout_revision;
        }
        const glm::mat4 vessel_to_anchor = glm::mat4_cast(vessel.rotation);
        for (const auto& part : visual.parts)
            place_rendered(scene, part.render, vessel.position, vessel_to_anchor * part.part_to_vessel);
        if (frame.focus.vessel == vessel.id && frame.preview) {
            wz_show_preview  = true;
            const auto& part = *frame.preview;
            const auto  kind = static_cast<size_t>(part.kind);
            const auto  look = frame.wz_preview_valid ? rendering.valid_preview_material : rendering.invalid_preview_material;
            if (!rendering.preview_render)
                rendering.preview_render = create_rendered(scene, rendering.part_meshes[kind], look);
            if (auto* p_object = scene.get(rendering.preview_render)) {
                p_object->simple_mesh.mesh           = rendering.part_meshes[kind];
                p_object->simple_pbr.material.handle = look;
            }
            place_rendered(scene, rendering.preview_render, vessel.position, vessel_to_anchor * pose_matrix(part.position, part.rotation));
        }
    }
    if (!wz_show_preview)
        destroy_rendered(scene, rendering.preview_render);
}
}

auto render_gameplay_world(gameplay_world_rendering& rendering, const gameplay_world_frame& frame, graphics::renderer& engine, graphics::render_scene& scene, thread_pool& workers) -> void {
    perf_zone_cpu zone("render_gameplay_world");
    sync_vessel_visuals(rendering, frame, engine, scene);
    sync_character_walker_visuals(rendering, frame, engine, scene);
    sync_cargo_crate_visuals(rendering, frame, engine, scene);
    sync_deposit_visuals(rendering, frame, engine, scene);
    auto& terrain = rendering.terrain_renderer;
    if (terrain.lod_coloring_enabled() != frame.wz_terrain_lod_coloring)
        terrain.toggle_lod_coloring();
    if (terrain.mesh_algorithm() != frame.terrain_mesh_algorithm)
        terrain.toggle_mesh_algorithm();
    if (frame.p_terrain_world && frame.terrain_cover)
        terrain.update(engine, scene, workers, *frame.p_terrain_world, *frame.terrain_cover, frame.terrain_interest_key, frame.terrain_interest_revision, frame.terrain_selection_revision);
}

auto close_gameplay_world_rendering(gameplay_world_rendering& rendering, graphics::renderer& engine, graphics::render_scene& scene) -> void {
    rendering.terrain_renderer.close(engine, scene);
    destroy_rendered(scene, rendering.preview_render);
    for (auto& [id, visual] : rendering.vessel_visuals)
        destroy_vessel_visual(scene, visual);
    rendering.vessel_visuals.clear();
    for (auto& [id, visual] : rendering.character_walker_visuals)
        destroy_character_walker_visual(scene, visual);
    rendering.character_walker_visuals.clear();
    for (auto* p_mesh : {&rendering.character_walker_mesh, &rendering.character_walker_arm_mesh}) {
        if (*p_mesh)
            engine.destroy_primary_mesh(*p_mesh);
        *p_mesh = {};
    }
    for (auto& [id, render] : rendering.cargo_crate_visuals)
        destroy_rendered(scene, render);
    rendering.cargo_crate_visuals.clear();
    if (rendering.cargo_crate_mesh)
        engine.destroy_primary_mesh(rendering.cargo_crate_mesh);
    rendering.cargo_crate_mesh = {};
    for (auto& [id, renders] : rendering.deposit_visuals)
        for (auto& render : renders)
            destroy_rendered(scene, render);
    rendering.deposit_visuals.clear();
    for (auto& model : rendering.deposit_models) {
        for (const auto& [mesh, material] : model.pieces)
            engine.destroy_primary_mesh(mesh);
        model = {};
    }
    for (auto& mesh : rendering.part_meshes) {
        if (mesh)
            engine.destroy_primary_mesh(mesh);
        mesh = {};
    }
}

auto displayed_station(std::span<const vessel_state> vessels, const character_walker_state& walker) -> std::optional<std::pair<const vessel_state*, const structure_part*>> {
    const auto vessel = std::ranges::find(vessels, walker.station_vessel, &vessel_state::id);
    if (!walker.station_vessel || vessel == vessels.end() || !vessel->group)
        return std::nullopt;
    const auto part = std::ranges::find(vessel->group->parts, walker.station_part, &structure_part::id);
    if (part == vessel->group->parts.end())
        return std::nullopt;
    return std::pair{&*vessel, &*part};
}
