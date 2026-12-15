#include "gameplay/client_state.hpp"
#include "graphics/asset_manager.hpp"
#include "graphics/cpu/mesh.hpp"
#include "graphics/renderer.hpp"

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

auto sync_cargo_crate_visuals(client_state& client, graphics::renderer& engine, graphics::render_scene& scene) -> void {
    auto& registry = client.object_registry;
    if (!client.displayed_cargo_crates.empty() && !client.cargo_crate_mesh) {
        graphics::asset_manager assets(engine);
        client.cargo_crate_mesh     = assets.upload_mesh(cargo_crate_mesh());
        client.cargo_crate_material = assets.upload_solid_material({.62f, .42f, .22f, 1}, 0, .8f);
    }
    std::erase_if(client.cargo_crate_objects, [&](const auto& item) {
        if (std::ranges::find(client.displayed_cargo_crates, item.first, &cargo_crate_state::id) != client.displayed_cargo_crates.end())
            return false;
        registry.destroy(item.second, scene);
        return true;
    });
    for (const auto& crate : client.displayed_cargo_crates) {
        auto& handle = client.cargo_crate_objects[crate.id];
        if (!handle) {
            handle                     = registry.create();
            auto& render               = registry.get(handle)->render_primary;
            render                     = scene.create_primary({});
            auto& object               = *scene.get(render);
            object.simple_mesh         = {.mesh = client.cargo_crate_mesh, .mesh_state = graphics::render_asset_state::ready};
            object.simple_pbr.material = {.handle = client.cargo_crate_material, .state = graphics::render_asset_state::ready};
        }
        registry.set_world_anchor(handle, crate.position, transform_change_kind::teleport);
        registry.set_local_transform(handle, {.rotation = crate.rotation}, transform_change_kind::teleport);
    }
}

auto sync_character_walker_visuals(client_state& client, graphics::renderer& engine, graphics::render_scene& scene) -> void {
    auto& registry = client.object_registry;
    if (!client.displayed_character_walkers.empty() && !client.character_walker_mesh) {
        graphics::asset_manager assets(engine);
        client.character_walker_mesh     = assets.upload_mesh(character_walker_mesh());
        client.character_walker_arm_mesh = assets.upload_mesh(character_walker_arm_mesh());
        client.character_walker_material = assets.upload_solid_material({.92f, .82f, .25f, 1}, 0, .6f);
    }
    const auto hidden = [&](character_walker_id id) { return client.focus.mode == player_game_control_mode::walker && client.focus.character == id && !client.wz_camera_detached; };
    std::erase_if(client.character_walker_objects, [&](const auto& item) {
        if (!hidden(item.first) && std::ranges::find(client.displayed_character_walkers, item.first, &character_walker_state::id) != client.displayed_character_walkers.end())
            return false;
        registry.destroy(item.second.root, scene);
        return true;
    });
    const auto give_mesh = [&](handle_client_game_object handle, handle_mesh_asset mesh) {
        auto& render               = registry.get(handle)->render_primary;
        render                     = scene.create_primary({});
        auto& object               = *scene.get(render);
        object.simple_mesh         = {.mesh = mesh, .mesh_state = graphics::render_asset_state::ready};
        object.simple_pbr.material = {.handle = client.character_walker_material, .state = graphics::render_asset_state::ready};
    };
    for (const auto& walker : client.displayed_character_walkers) {
        if (hidden(walker.id))
            continue;
        auto& visual = client.character_walker_objects[walker.id];
        if (!visual.root) {
            visual.root = registry.create();
            give_mesh(visual.root, client.character_walker_mesh);
            for (size_t side = 0; side < visual.arms.size(); ++side) {
                visual.arms[side] = registry.create({.translation = k_shoulders[side]}, visual.root);
                give_mesh(visual.arms[side], client.character_walker_arm_mesh);
            }
        }
        // On a station the body turns to the handle and both arms reach for it; this stands in for
        // animation until the renderer has skinning.
        auto                     rotation = walker.reference * glm::angleAxis(walker.yaw, glm::vec3{0, 1, 0});
        std::optional<glm::vec3> handle;
        if (const auto station = displayed_station(client, walker))
            if (const auto local = station_position(*station->second))
                handle = glm::vec3{station->first->position + glm::dvec3{station->first->rotation * *local} - walker.position};
        if (handle) {
            const auto flat = glm::conjugate(walker.reference) * *handle;
            rotation        = walker.reference * glm::angleAxis(std::atan2(flat.x, flat.z), glm::vec3{0, 1, 0});
        }
        registry.set_world_anchor(visual.root, walker.position, transform_change_kind::teleport);
        registry.set_local_transform(visual.root, {.rotation = rotation}, transform_change_kind::teleport);
        for (size_t side = 0; side < visual.arms.size(); ++side) {
            auto arm = glm::angleAxis(side ? -0.08f : 0.08f, glm::vec3{0, 0, 1});
            if (handle) {
                const auto reach = glm::conjugate(rotation) * *handle - k_shoulders[side];
                if (glm::length(reach) > 1e-3f)
                    arm = shortest_arc(glm::vec3{0, -1, 0}, glm::normalize(reach));
            }
            registry.set_local_transform(visual.arms[side], {.translation = k_shoulders[side], .rotation = arm}, transform_change_kind::teleport);
        }
    }
}
}

auto sync_vessel_visuals(client_state& client, graphics::renderer& engine, graphics::render_scene& scene) -> void {
    auto& registry = client.object_registry;
    if (!client.displayed_vessels.empty() && !client.part_meshes.front()) {
        graphics::asset_manager assets(engine);
        for (size_t i = 0; i < client.part_meshes.size(); ++i)
            client.part_meshes[i] = assets.upload_mesh(pieces_mesh(part_definition(static_cast<part_kind>(i)).pieces));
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
             }
        };
        for (size_t i = 0; i < looks.size(); ++i) {
            const auto& [color, metalness, roughness] = looks[i];
            client.part_materials[i]                  = assets.upload_solid_material(color, metalness, roughness);
        }
        client.valid_preview_material   = assets.upload_solid_material({.18f, .92f, .54f, 1}, 0, .65f);
        client.invalid_preview_material = assets.upload_solid_material({.94f, .12f, .18f, 1}, 0, .65f);
    }
    const auto set_mesh = [&](handle_client_game_object handle, part_kind kind, handle_primary_pbr_material material) {
        auto& render = registry.get(handle)->render_primary;
        if (!render)
            render = scene.create_primary({});
        auto& object               = *scene.get(render);
        object.simple_mesh         = {.mesh = client.part_meshes[static_cast<size_t>(kind)], .mesh_state = graphics::render_asset_state::ready};
        object.simple_pbr.material = {.handle = material, .state = graphics::render_asset_state::ready};
    };
    std::erase_if(client.vessel_objects, [&](const auto& item) {
        if (std::ranges::find(client.displayed_vessels, item.first, &vessel_state::id) != client.displayed_vessels.end())
            return false;
        registry.destroy(item.second.root, scene);
        return true;
    });
    bool show_preview = false;
    for (const auto& v : client.displayed_vessels) {
        auto& visual = client.vessel_objects[v.id];
        if (visual.revision != v.layout_revision) {
            if (visual.root)
                registry.destroy(visual.root, scene);
            visual.root = registry.create();
            for (const auto& p : v.group->parts) {
                auto handle = registry.create({.translation = p.position, .rotation = p.rotation}, visual.root);
                set_mesh(handle, p.kind, client.part_materials[static_cast<size_t>(p.kind)]);
            }
            visual.revision = v.layout_revision;
        }
        registry.set_world_anchor(visual.root, v.position, transform_change_kind::teleport);
        registry.set_local_transform(visual.root, {.rotation = v.rotation}, transform_change_kind::teleport);
        if (client.focus.vessel == v.id && client.preview) {
            show_preview  = true;
            const auto& p = *client.preview;
            if (!client.preview_object)
                client.preview_object = registry.create();
            set_mesh(client.preview_object, p.kind, client.preview_valid ? client.valid_preview_material : client.invalid_preview_material);
            registry.set_world_anchor(client.preview_object, v.position, transform_change_kind::teleport);
            registry.set_local_transform(client.preview_object, {.translation = v.rotation * p.position, .rotation = v.rotation * p.rotation}, transform_change_kind::teleport);
        }
    }
    if (!show_preview && client.preview_object) {
        registry.destroy(client.preview_object, scene);
        client.preview_object = {};
    }
    sync_character_walker_visuals(client, engine, scene);
    sync_cargo_crate_visuals(client, engine, scene);
}

auto close_client_vessels(client_state& client, graphics::renderer& engine, graphics::render_scene& scene) -> void {
    if (client.preview_object)
        client.object_registry.destroy(client.preview_object, scene);
    client.preview_object = {};
    for (const auto& [id, visual] : client.vessel_objects)
        client.object_registry.destroy(visual.root, scene);
    client.vessel_objects.clear();
    for (const auto& [id, visual] : client.character_walker_objects)
        client.object_registry.destroy(visual.root, scene);
    client.character_walker_objects.clear();
    for (auto* p_mesh : {&client.character_walker_mesh, &client.character_walker_arm_mesh}) {
        if (*p_mesh)
            engine.destroy_primary_mesh(*p_mesh);
        *p_mesh = {};
    }
    for (const auto& [id, handle] : client.cargo_crate_objects)
        client.object_registry.destroy(handle, scene);
    client.cargo_crate_objects.clear();
    if (client.cargo_crate_mesh)
        engine.destroy_primary_mesh(client.cargo_crate_mesh);
    client.cargo_crate_mesh = {};
    for (auto& mesh : client.part_meshes) {
        if (mesh)
            engine.destroy_primary_mesh(mesh);
        mesh = {};
    }
}
