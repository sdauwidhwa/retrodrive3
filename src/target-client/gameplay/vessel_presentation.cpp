#include "gameplay/game_content.hpp"
#include "gameplay/gameplay_world_rendering.hpp"
#include "gameplay/wind.hpp"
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

// Rings carried along the curve by parallel transport, so the tube does not twist.
auto tube_mesh(std::span<const glm::vec3> points, float radius) -> graphics::cpu_mesh {
    constexpr uint32_t sides = 8;
    graphics::cpu_mesh mesh;
    mesh.vertices().resize(points.size() * (sides + 1));
    auto       positions = mesh.vertices().enable_positions();
    auto       normals   = mesh.vertices().enable_normals();
    auto       tangents  = mesh.vertices().enable_tangents();
    auto       uv        = mesh.vertices().enable_texcoords0();
    const auto heading   = [&](size_t i) { return glm::normalize(points[std::min(i + 1, points.size() - 1)] - points[i ? i - 1 : 0]); };
    auto       side      = glm::normalize(glm::cross(heading(0), std::abs(heading(0).y) < 0.9f ? glm::vec3{0, 1, 0} : glm::vec3{1, 0, 0}));
    float      along{};
    for (size_t i = 0; i < points.size(); ++i) {
        const auto forward = heading(i);
        side               = glm::normalize(side - forward * glm::dot(side, forward));
        const auto up      = glm::cross(forward, side);
        if (i)
            along += glm::distance(points[i - 1], points[i]);
        for (uint32_t j = 0; j <= sides; ++j) {
            const float angle = glm::two_pi<float>() * static_cast<float>(j) / sides;
            const auto  out   = side * std::cos(angle) + up * std::sin(angle);
            const auto  index = i * (sides + 1) + j;
            positions[index]  = points[i] + out * radius;
            normals[index]    = out;
            tangents[index]   = {forward, 1};
            uv[index]         = {static_cast<float>(j) / sides, along};
        }
    }
    for (uint32_t i = 0; i + 1 < points.size(); ++i)
        for (uint32_t j = 0; j < sides; ++j) {
            const uint32_t a = i * (sides + 1) + j, b = a + 1, c = a + sides + 1, d = c + 1;
            mesh.indices().push_triangle(a, b, c);
            mesh.indices().push_triangle(b, d, c);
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

auto destroy_vessel_visual(graphics::renderer& engine, graphics::render_scene& scene, gameplay_world_rendering::vessel_visual& visual) -> void {
    for (auto& part : visual.parts)
        destroy_rendered(scene, part.render);
    visual.parts.clear();
    for (auto& rotor : visual.rotors)
        for (auto* p_render : {&rotor.head, &rotor.rotor})
            destroy_rendered(scene, *p_render);
    visual.rotors.clear();
    for (auto& render : visual.connections)
        destroy_rendered(scene, render);
    visual.connections.clear();
    visual.connection_bodies.clear();
    for (const auto mesh : visual.connection_meshes)
        engine.destroy_primary_mesh(mesh);
    visual.connection_meshes.clear();
    for (const auto mesh : visual.part_meshes)
        engine.destroy_primary_mesh(mesh);
    visual.part_meshes.clear();
}

auto destroy_preview_connection(graphics::renderer& engine, graphics::render_scene& scene, gameplay_world_rendering& rendering) -> void {
    destroy_rendered(scene, rendering.preview_connection_render);
    if (rendering.preview_connection_mesh)
        engine.destroy_primary_mesh(rendering.preview_connection_mesh);
    rendering.preview_connection_mesh = {};
    rendering.preview_connection_shown.reset();
}

// Free sockets of the shown kind on the vessel built on; the aimed and the started one stand out.
auto sync_socket_markers(gameplay_world_rendering& rendering, const gameplay_world_frame& frame, graphics::render_scene& scene) -> void {
    size_t     used{};
    const auto focused = std::ranges::find(frame.vessels, frame.build_vessel, &vessel_state::id);
    if (frame.shown_socket_kind && focused != frame.vessels.end() && focused->posed) {
        const auto& layout = *focused->posed;
        for (const auto& part : layout.parts) {
            const auto& sockets = part_definition(part.kind).sockets;
            for (uint16_t i = 0; i < sockets.size(); ++i) {
                const auto kind = sockets[i].kind.index;
                if (kind != *frame.shown_socket_kind)
                    continue;
                const structure_socket socket{part.id, i};
                const bool             wz_marked = socket == frame.aimed_socket || socket == frame.connection_start;
                if (socket_taken(layout, socket) && !wz_marked)
                    continue;
                const auto look = wz_marked ? rendering.valid_preview_material : rendering.connection_materials[kind.value];
                if (used == rendering.socket_markers.size())
                    rendering.socket_markers.push_back(create_rendered(scene, rendering.socket_marker_mesh, look));
                if (auto* p_object = scene.get(rendering.socket_markers[used]))
                    p_object->simple_pbr.material.handle = look;
                const float size = std::max(0.04f, 1.6f * connection_kind_definition_of(kind).radius) * (wz_marked ? 1.5f : 1.f);
                place_rendered(scene, rendering.socket_markers[used++], focused->position, glm::scale(pose_matrix(focused->rotation * (part.position + part.rotation * sockets[i].position), focused->rotation * part.rotation), glm::vec3{size}));
            }
        }
    }
    while (rendering.socket_markers.size() > used) {
        destroy_rendered(scene, rendering.socket_markers.back());
        rendering.socket_markers.pop_back();
    }
}

auto destroy_character_walker_visual(graphics::render_scene& scene, gameplay_world_rendering::character_walker_visual& visual) -> void {
    destroy_rendered(scene, visual.body);
    for (auto& arm : visual.arms)
        destroy_rendered(scene, arm);
    destroy_rendered(scene, visual.carried);
    for (auto& rod : visual.held)
        destroy_rendered(scene, rod);
}

auto deposit_model_file(deposit_resource resource, deposit_class kind) -> std::string {
    const auto& definition = deposit_resource_of(resource);
    return kind == deposit_class::core ? definition.core_model : definition.finite_model;
}

auto deposit_model_of(gameplay_world_rendering& rendering, const deposit& value, graphics::renderer& engine) -> const gameplay_world_rendering::deposit_model& {
    auto& model = rendering.deposit_models[{value.resource, value.id.kind}];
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

auto sync_monolith_visuals(gameplay_world_rendering& rendering, const gameplay_world_frame& frame, graphics::renderer& engine, graphics::render_scene& scene) -> void {
    if (!frame.faction_monoliths.empty() && !rendering.monolith_mesh) {
        graphics::asset_manager assets(engine);
        const std::array        pieces{box_piece({}, k_faction_monolith_half_extent)};
        rendering.monolith_mesh     = assets.upload_mesh(pieces_mesh(pieces));
        rendering.monolith_material = assets.upload_solid_material({.05f, .05f, .06f, 1}, .3f, .25f);
    }
    for (const auto& monolith : frame.faction_monoliths) {
        auto& render = rendering.monolith_visuals[monolith.faction];
        if (!render)
            render = create_rendered(scene, rendering.monolith_mesh, rendering.monolith_material);
        place_rendered(scene, render, monolith.center, glm::mat4_cast(monolith.rotation));
    }
}

// Part meshes and materials by kind, made once something needs them.
auto ensure_part_meshes(gameplay_world_rendering& rendering, graphics::renderer& engine) -> void {
    if (!rendering.part_meshes.empty())
        return;
    graphics::asset_manager assets(engine);
    for (const auto& definition : game_content().parts) {
        rendering.part_meshes.push_back(definition.geometry ? assets.upload_mesh(pieces_mesh(definition.geometry->pieces)) : handle_mesh_asset{});
        auto& fill_meshes = rendering.part_fill_meshes.emplace_back();
        if (const auto* p_storage = find_module<gameplay_container_module>(definition))
            for (const auto& step : p_storage->fill_steps)
                fill_meshes.push_back(assets.upload_mesh(pieces_mesh(step.pieces)));
        auto& [head, rotor] = rendering.part_rotor_meshes.emplace_back();
        if (const auto* p_propeller = find_module<shaft_propeller_module>(definition)) {
            if (!p_propeller->head_pieces.empty())
                head = assets.upload_mesh(pieces_mesh(p_propeller->head_pieces));
            if (!p_propeller->rotor_pieces.empty())
                rotor = assets.upload_mesh(pieces_mesh(p_propeller->rotor_pieces));
        }
        rendering.part_materials.push_back(assets.upload_solid_material(definition.appearance.color, definition.appearance.metalness, definition.appearance.roughness));
    }
}

// The part mesh for a part kind holding these inventories, with its fill step.
auto filled_part_mesh(const gameplay_world_rendering& rendering, part_kind kind, std::span<const inventory_instance> held) -> handle_mesh_asset {
    if (const auto* p_storage = find_module<gameplay_container_module>(part_definition(kind)))
        if (const auto step = container_fill_step_of(*p_storage, held))
            return rendering.part_fill_meshes[kind.value][*step];
    return rendering.part_meshes[kind.value];
}

// The bulky item carried in both hands, if it is a part, with what it holds.
auto carried_part(const character_walker_state& walker) -> std::optional<std::pair<part_kind, const item_stack*>> {
    if (!walker.inventories)
        return std::nullopt;
    for (const auto& inventory : *walker.inventories)
        for (const auto& stack : inventory.content)
            if (item_definition_of(stack.kind).category == item_category::bulky)
                if (const auto part = game_content().item_parts[stack.kind.value])
                    return std::pair{*part, &stack};
    return std::nullopt;
}

// Sets a render object to the mesh, creating it if needed, or removes it without one.
auto show_rendered(graphics::render_scene& scene, handle_rendered_object_primary& render, handle_mesh_asset mesh, handle_primary_pbr_material material) -> void {
    if (!mesh) {
        destroy_rendered(scene, render);
        return;
    }
    if (!render)
        render = create_rendered(scene, mesh, material);
    if (auto* p_object = scene.get(render)) {
        p_object->simple_mesh.mesh           = mesh;
        p_object->simple_pbr.material.handle = material;
    }
}

// Placeholder rods stand for held items until items have models: as long as the item, held near
// one end, pointing along +Z.
auto held_rod_mesh(gameplay_world_rendering& rendering, graphics::renderer& engine, item_kind kind) -> handle_mesh_asset {
    auto& mesh = rendering.held_rod_meshes[kind];
    if (!mesh) {
        const auto* p_holdable = find_module<holdable_module>(item_definition_of(kind));
        const float length     = std::max(p_holdable ? static_cast<float>(p_holdable->length) : 0.3f, 0.1f);
        mesh                   = graphics::asset_manager(engine).upload_mesh(pieces_mesh(std::array{box_piece({0, 0, length / 2 - 0.1f}, {0.02f, 0.02f, length / 2})}));
    }
    return mesh;
}

// The body and arms of each walker but the one seen from inside; for every walker, what it carries
// in both hands and placeholder rods for what its hands hold. Seen from inside, those sit low in
// the view, the carried part ahead and the rods to the sides.
auto sync_character_walker_visuals(gameplay_world_rendering& rendering, const gameplay_world_frame& frame, graphics::renderer& engine, graphics::render_scene& scene) -> void {
    if (!frame.character_walkers.empty() && !rendering.character_walker_mesh) {
        graphics::asset_manager assets(engine);
        rendering.character_walker_mesh     = assets.upload_mesh(character_walker_mesh());
        rendering.character_walker_arm_mesh = assets.upload_mesh(character_walker_arm_mesh());
        rendering.character_walker_material = assets.upload_solid_material({.92f, .82f, .25f, 1}, 0, .6f);
        rendering.held_rod_material         = assets.upload_solid_material({1, .77f, .33f, 1}, 0, .7f);
    }
    const auto inside = [&](character_walker_id id) { return frame.focus.mode == player_game_control_mode::walker && frame.focus.character == id && !frame.wz_camera_detached; };
    std::erase_if(rendering.character_walker_visuals, [&](auto& item) {
        if (std::ranges::find(frame.character_walkers, item.first, &character_walker_state::id) != frame.character_walkers.end())
            return false;
        destroy_character_walker_visual(scene, item.second);
        return true;
    });
    const glm::dvec3 camera = frame.render_origin_world + glm::dvec3{frame.camera_render_position};
    for (const auto& walker : frame.character_walkers) {
        auto&      visual    = rendering.character_walker_visuals[walker.id];
        const bool wz_inside = inside(walker.id);
        const auto carried   = carried_part(walker);
        if (carried)
            ensure_part_meshes(rendering, engine);
        show_rendered(scene, visual.carried, carried ? filled_part_mesh(rendering, carried->first, carried->second->inventories) : handle_mesh_asset{}, carried ? rendering.part_materials[carried->first.value] : handle_primary_pbr_material{});
        std::array<std::optional<item_kind>, 2> held;
        if (walker.inventories) {
            if (const auto* p_main = held_stack(*walker.inventories, walker.id, walker.held_main_hand))
                held[0] = p_main->kind;
            if (const auto* p_off = held_stack(*walker.inventories, walker.id, walker.held_off_hand); p_off && p_off != held_stack(*walker.inventories, walker.id, walker.held_main_hand))
                held[1] = p_off->kind;
        }
        const bool wz_two_hands = held[0] && find_module<holdable_module>(item_definition_of(*held[0]))->grip == item_grip::two_hands;
        for (size_t hand = 0; hand < 2; ++hand)
            show_rendered(scene, visual.held[hand], held[hand] ? held_rod_mesh(rendering, engine, *held[hand]) : handle_mesh_asset{}, rendering.held_rod_material);

        if (wz_inside) {
            destroy_rendered(scene, visual.body);
            for (auto& arm : visual.arms)
                destroy_rendered(scene, arm);
            const glm::mat4 view = glm::mat4_cast(frame.camera_rotation);
            place_rendered(scene, visual.carried, camera, view * pose_matrix({0, -0.4f, 0.55f}, glm::quat{1, 0, 0, 0}));
            const auto upward = glm::angleAxis(-1.0f, glm::vec3{1, 0, 0});
            place_rendered(scene, visual.held[0], camera, view * pose_matrix({wz_two_hands ? -0.12f : -0.24f, -0.3f, 0.45f}, upward));
            place_rendered(scene, visual.held[1], camera, view * pose_matrix({0.24f, -0.3f, 0.45f}, upward));
            continue;
        }
        if (!visual.body) {
            visual.body = create_rendered(scene, rendering.character_walker_mesh, rendering.character_walker_material);
            for (auto& arm : visual.arms)
                arm = create_rendered(scene, rendering.character_walker_arm_mesh, rendering.character_walker_material);
        }
        // On a seat the body turns to the handle and both arms reach for it, and a carried part is
        // held ahead at the chest; this stands in for animation until the renderer has skinning.
        auto                     rotation = walker.reference * walker.stance;
        std::optional<glm::vec3> handle;
        if (const auto seat = displayed_seat(frame.vessels, walker))
            if (const auto local = seat_position(*seat->second, walker.seat_index))
                handle = glm::vec3{seat->first->position + glm::dvec3{seat->first->rotation * *local} - walker.position};
        if (handle) {
            const auto flat = glm::conjugate(walker.reference) * *handle;
            rotation        = walker.reference * glm::angleAxis(std::atan2(flat.x, flat.z), glm::vec3{0, 1, 0});
        }
        const glm::mat4     body_to_anchor = glm::mat4_cast(rotation);
        constexpr glm::vec3 k_carried_at{0, 0.2f, 0.42f};
        place_rendered(scene, visual.body, walker.position, body_to_anchor);
        place_rendered(scene, visual.carried, walker.position, body_to_anchor * pose_matrix(k_carried_at, glm::quat{1, 0, 0, 0}));
        for (size_t side = 0; side < visual.arms.size(); ++side) {
            auto                     arm = glm::angleAxis(side ? -0.08f : 0.08f, glm::vec3{0, 0, 1});
            std::optional<glm::vec3> reach;
            if (handle)
                reach = glm::conjugate(rotation) * *handle - k_shoulders[side];
            else if (carried)
                reach = k_carried_at + glm::vec3{side ? -0.12f : 0.12f, 0, 0} - k_shoulders[side];
            if (reach && glm::length(*reach) > 1e-3f)
                arm = shortest_arc(glm::vec3{0, -1, 0}, glm::normalize(*reach));
            const auto arm_to_anchor = body_to_anchor * pose_matrix(k_shoulders[side], arm);
            place_rendered(scene, visual.arms[side], walker.position, arm_to_anchor);
            // Shoulder 1 is the right one, which the main hand is.
            if (const size_t hand = side ? 0 : 1; visual.held[hand])
                place_rendered(scene, visual.held[hand], walker.position, arm_to_anchor * pose_matrix({0, -0.64f, 0}, glm::quat{1, 0, 0, 0}));
        }
    }
}

auto place_rotor(graphics::render_scene& scene, const gameplay_world_frame& frame, const shaft_propeller_module& propeller, handle_rendered_object_primary head, handle_rendered_object_primary rotor, const glm::dvec3& anchor, const glm::mat4& part_to_anchor, glm::vec3 velocity, float angle) -> void {
    const auto point   = anchor + glm::dvec3{
                                      part_to_anchor * glm::vec4{propeller.application_point, 1}
    };
    const auto seed    = frame.p_terrain_world->seed();
    const auto airflow = glm::transpose(glm::mat3{part_to_anchor}) * (wind_at(seed, point, terrain_system::environment_at(seed, point)) - velocity);
    const auto posed   = part_to_anchor * glm::mat4_cast(propeller_head(propeller, airflow));
    place_rendered(scene, head, anchor, posed);
    place_rendered(scene, rotor, anchor, posed * pose_matrix(propeller.application_point, glm::angleAxis(angle, propeller.thrust_direction)) * pose_matrix(-propeller.application_point, glm::quat{1, 0, 0, 0}));
}

auto sync_vessel_visuals(gameplay_world_rendering& rendering, const gameplay_world_frame& frame, graphics::renderer& engine, graphics::render_scene& scene) -> void {
    if ((!frame.vessels.empty() || frame.preview) && !rendering.socket_marker_mesh) {
        ensure_part_meshes(rendering, engine);
        graphics::asset_manager assets(engine);
        for (const auto& definition : game_content().connection_kinds)
            rendering.connection_materials.push_back(assets.upload_solid_material(definition.appearance.color, definition.appearance.metalness, definition.appearance.roughness));
        rendering.socket_marker_mesh       = assets.upload_mesh(pieces_mesh(std::array{box_piece({}, glm::vec3{1})}));
        rendering.valid_preview_material   = assets.upload_solid_material({.18f, .92f, .54f, 1}, 0, .65f);
        rendering.invalid_preview_material = assets.upload_solid_material({.94f, .12f, .18f, 1}, 0, .65f);
    }
    std::erase_if(rendering.vessel_visuals, [&](auto& item) {
        if (std::ranges::find(frame.vessels, item.first, &vessel_state::id) != frame.vessels.end())
            return false;
        destroy_vessel_visual(engine, scene, item.second);
        return true;
    });
    const auto rotor_seconds   = static_cast<float>(std::clamp(frame.vessel_render_time - std::exchange(rendering.rotor_time, frame.vessel_render_time), 0.0, 0.25));
    bool       wz_show_preview = false;
    const auto show_preview    = [&](glm::dvec3 anchor, const glm::mat4& part_to_anchor) {
        wz_show_preview  = true;
        const auto& part = *frame.preview;
        const auto  look = frame.wz_preview_valid ? rendering.valid_preview_material : rendering.invalid_preview_material;
        auto        mesh = rendering.part_meshes[part.kind.value];
        if (!mesh) {
            if (!rendering.preview_part_mesh || rendering.preview_part_mesh_shape != std::pair{part.kind, part.parameters}) {
                destroy_rendered(scene, rendering.preview_render);
                if (rendering.preview_part_mesh)
                    engine.destroy_primary_mesh(rendering.preview_part_mesh);
                rendering.preview_part_mesh       = graphics::asset_manager(engine).upload_mesh(pieces_mesh(part_geometry_of(part)->pieces));
                rendering.preview_part_mesh_shape = {part.kind, part.parameters};
            }
            mesh = rendering.preview_part_mesh;
        }
        if (!rendering.preview_render)
            rendering.preview_render = create_rendered(scene, mesh, look);
        if (auto* p_object = scene.get(rendering.preview_render)) {
            p_object->simple_mesh.mesh           = mesh;
            p_object->simple_pbr.material.handle = look;
        }
        place_rendered(scene, rendering.preview_render, anchor, part_to_anchor);
        for (size_t i = 0; i < rendering.preview_rotor_renders.size(); ++i)
            show_rendered(scene, rendering.preview_rotor_renders[i], rendering.part_rotor_meshes[part.kind.value][i], look);
        if (const auto* p_propeller = find_module<shaft_propeller_module>(part_definition(part.kind)); p_propeller && frame.p_terrain_world)
            place_rotor(scene, frame, *p_propeller, rendering.preview_rotor_renders[0], rendering.preview_rotor_renders[1], anchor, part_to_anchor, {}, 0);
    };
    if (frame.preview && frame.preview_anchor)
        show_preview(*frame.preview_anchor, pose_matrix(frame.preview->position, frame.preview->rotation));
    for (const auto& vessel : frame.vessels) {
        auto& visual = rendering.vessel_visuals[vessel.id];
        if (visual.layout_revision != vessel.layout_revision) {
            std::map<structure_part_id, float> angles;
            for (const auto& rotor : visual.rotors)
                angles.emplace(rotor.part, rotor.angle);
            destroy_vessel_visual(engine, scene, visual);
            graphics::asset_manager assets(engine);
            const auto              bodies = map_structure_bodies(*vessel.layout);
            for (const auto& connection : vessel.layout->connections) {
                const auto kind = connection_kind_of(*vessel.layout, connection);
                visual.connection_meshes.push_back(assets.upload_mesh(tube_mesh(connection_curve(*vessel.layout, connection), connection_kind_definition_of(kind).radius)));
                visual.connections.push_back(create_rendered(scene, visual.connection_meshes.back(), rendering.connection_materials[kind.value]));
                visual.connection_bodies.push_back(bodies.body_of(connection.ends[0].part));
            }
            for (const auto& part : vessel.layout->parts) {
                const auto kind     = part.kind.value;
                const auto geometry = part_geometry_of(part);
                for (uint8_t segment = 0; segment < geometry->segments(); ++segment) {
                    auto mesh = rendering.part_meshes[kind];
                    if (!mesh) {
                        std::vector<convex_piece> pieces;
                        for (size_t i = 0; i < geometry->pieces.size(); ++i)
                            if (geometry->piece_segments[i] == segment)
                                pieces.push_back(geometry->pieces[i]);
                        mesh = assets.upload_mesh(pieces_mesh(pieces));
                        visual.part_meshes.push_back(mesh);
                    }
                    visual.parts.push_back({
                        .render       = create_rendered(scene, mesh, rendering.part_materials[kind]),
                        .part_to_body = pose_matrix(part.position, part.rotation),
                        .body         = bodies.body_of({part.id, segment}),
                        .part         = part.id,
                        .kind         = part.kind,
                    });
                }
            }
            for (const auto& part : vessel.layout->parts) {
                const auto& [head, rotor] = rendering.part_rotor_meshes[part.kind.value];
                if (!head && !rotor)
                    continue;
                const auto material = rendering.part_materials[part.kind.value];
                visual.rotors.push_back({
                    .head         = head ? create_rendered(scene, head, material) : handle_rendered_object_primary{},
                    .rotor        = rotor ? create_rendered(scene, rotor, material) : handle_rendered_object_primary{},
                    .part_to_body = pose_matrix(part.position, part.rotation),
                    .body         = bodies.body_of(part.id),
                    .part         = part.id,
                    .kind         = part.kind,
                    .angle        = angles[part.id],
                });
            }
            if (!visual.rotors.empty())
                for (const auto& transmission : shaft_transmissions(*vessel.layout))
                    for (const auto& turning : transmission.v_rotors)
                        if (const auto found = std::ranges::find(visual.rotors, turning.part, &gameplay_world_rendering::rotor_visual::part); found != visual.rotors.end()) {
                            found->transmission_root = transmission.root;
                            found->factor            = turning.factor;
                        }
            visual.layout_revision = vessel.layout_revision;
        }
        const glm::mat4        vessel_to_anchor = glm::mat4_cast(vessel.rotation);
        std::vector<glm::mat4> v_body_to_anchor{vessel_to_anchor};
        for (const auto& body : vessel.bodies)
            v_body_to_anchor.push_back(vessel_to_anchor * pose_matrix(glm::conjugate(vessel.rotation) * glm::vec3{body.position - vessel.position}, glm::normalize(glm::conjugate(vessel.rotation) * body.rotation)));
        const auto body_to_anchor = [&](uint32_t body) { return body < v_body_to_anchor.size() ? v_body_to_anchor[body] : vessel_to_anchor; };
        for (auto& part : visual.parts) {
            if (const auto& fill_meshes = rendering.part_fill_meshes[part.kind.value]; !fill_meshes.empty()) {
                const auto* p_held = vessel.inventories ? find_part_inventories(*vessel.inventories, part.part) : nullptr;
                if (auto* p_object = scene.get(part.render))
                    p_object->simple_mesh.mesh = filled_part_mesh(rendering, part.kind, p_held ? std::span{p_held->inventories} : std::span<const inventory_instance>{});
            }
            place_rendered(scene, part.render, vessel.position, body_to_anchor(part.body) * part.part_to_body);
        }
        for (auto& rotor : visual.rotors) {
            if (const auto speed = std::ranges::find(vessel.shafts.speeds, rotor.transmission_root, &shaft_speed::root); speed != vessel.shafts.speeds.end())
                rotor.angle = std::remainder(rotor.angle + speed->speed * rotor.factor * rotor_seconds, glm::two_pi<float>());
            if (frame.p_terrain_world)
                place_rotor(scene, frame, *find_module<shaft_propeller_module>(part_definition(rotor.kind)), rotor.head, rotor.rotor, vessel.position, body_to_anchor(rotor.body) * rotor.part_to_body, vessel.linear_velocity, rotor.angle);
        }
        for (size_t i = 0; i < visual.connections.size(); ++i)
            place_rendered(scene, visual.connections[i], vessel.position, body_to_anchor(visual.connection_bodies[i]));
        if (frame.build_vessel == vessel.id && frame.preview_connection) {
            const auto key = std::tuple{vessel.id, vessel.layout_revision, *frame.preview_connection};
            if (rendering.preview_connection_shown != key) {
                destroy_preview_connection(engine, scene, rendering);
                const auto& layout = *vessel.posed;
                const auto  points = connection_curve(layout, *frame.preview_connection);
                if (points.size() > 1) {
                    graphics::asset_manager assets(engine);
                    rendering.preview_connection_mesh   = assets.upload_mesh(tube_mesh(points, connection_kind_definition_of(connection_kind_of(layout, *frame.preview_connection)).radius * 1.05f));
                    rendering.preview_connection_render = create_rendered(scene, rendering.preview_connection_mesh, rendering.valid_preview_material);
                }
                rendering.preview_connection_shown = key;
            }
            if (auto* p_object = scene.get(rendering.preview_connection_render))
                p_object->simple_pbr.material.handle = frame.wz_preview_valid ? rendering.valid_preview_material : rendering.invalid_preview_material;
            place_rendered(scene, rendering.preview_connection_render, vessel.position, vessel_to_anchor);
        }
        if (frame.build_vessel == vessel.id && frame.preview && !frame.preview_anchor)
            show_preview(vessel.position, vessel_to_anchor * pose_matrix(frame.preview->position, frame.preview->rotation));
    }
    if (!wz_show_preview) {
        destroy_rendered(scene, rendering.preview_render);
        for (auto& render : rendering.preview_rotor_renders)
            destroy_rendered(scene, render);
    }
    if (!frame.preview_connection && rendering.preview_connection_shown)
        destroy_preview_connection(engine, scene, rendering);
    sync_socket_markers(rendering, frame, scene);
}
}

auto render_gameplay_world(gameplay_world_rendering& rendering, const gameplay_world_frame& frame, graphics::renderer& engine, graphics::render_scene& scene, thread_pool& workers) -> void {
    perf_zone_cpu zone("render_gameplay_world");
    sync_vessel_visuals(rendering, frame, engine, scene);
    sync_character_walker_visuals(rendering, frame, engine, scene);
    sync_deposit_visuals(rendering, frame, engine, scene);
    sync_monolith_visuals(rendering, frame, engine, scene);
    auto& terrain = rendering.terrain_renderer;
    if (terrain.lod_coloring_enabled() != frame.wz_terrain_lod_coloring)
        terrain.toggle_lod_coloring();
    if (terrain.mesh_algorithm() != frame.terrain_mesh_algorithm)
        terrain.toggle_mesh_algorithm();
    if (frame.p_terrain_world && frame.terrain_cover)
        terrain.update(engine, scene, workers, *frame.p_terrain_world, *frame.terrain_cover, frame.terrain_interest_key, frame.terrain_interest_revision, frame.terrain_selection_revision);
    if (frame.p_terrain_world)
        rendering.tree_renderer.update(engine, scene, workers, frame.p_terrain_world->seed(), frame.render_origin_world + glm::dvec3{frame.camera_render_position}, frame.felled_trees);
}

auto close_gameplay_world_rendering(gameplay_world_rendering& rendering, graphics::renderer& engine, graphics::render_scene& scene) -> void {
    rendering.terrain_renderer.close(engine, scene);
    rendering.tree_renderer.close(engine, scene);
    destroy_rendered(scene, rendering.preview_render);
    for (auto& render : rendering.preview_rotor_renders)
        destroy_rendered(scene, render);
    if (rendering.preview_part_mesh)
        engine.destroy_primary_mesh(rendering.preview_part_mesh);
    rendering.preview_part_mesh = {};
    destroy_preview_connection(engine, scene, rendering);
    for (auto& render : rendering.socket_markers)
        destroy_rendered(scene, render);
    rendering.socket_markers.clear();
    if (rendering.socket_marker_mesh)
        engine.destroy_primary_mesh(rendering.socket_marker_mesh);
    rendering.socket_marker_mesh = {};
    rendering.connection_materials.clear();
    for (auto& [id, visual] : rendering.vessel_visuals)
        destroy_vessel_visual(engine, scene, visual);
    rendering.vessel_visuals.clear();
    for (auto& [id, visual] : rendering.character_walker_visuals)
        destroy_character_walker_visual(scene, visual);
    rendering.character_walker_visuals.clear();
    for (auto* p_mesh : {&rendering.character_walker_mesh, &rendering.character_walker_arm_mesh}) {
        if (*p_mesh)
            engine.destroy_primary_mesh(*p_mesh);
        *p_mesh = {};
    }
    for (auto& [id, renders] : rendering.deposit_visuals)
        for (auto& render : renders)
            destroy_rendered(scene, render);
    rendering.deposit_visuals.clear();
    for (const auto& [key, model] : rendering.deposit_models)
        for (const auto& [mesh, material] : model.pieces)
            engine.destroy_primary_mesh(mesh);
    rendering.deposit_models.clear();
    for (auto& [id, render] : rendering.monolith_visuals)
        destroy_rendered(scene, render);
    rendering.monolith_visuals.clear();
    if (rendering.monolith_mesh)
        engine.destroy_primary_mesh(rendering.monolith_mesh);
    rendering.monolith_mesh = {};
    for (auto& mesh : rendering.part_meshes)
        if (mesh)
            engine.destroy_primary_mesh(mesh);
    rendering.part_meshes.clear();
    for (const auto& meshes : rendering.part_fill_meshes)
        for (const auto mesh : meshes)
            engine.destroy_primary_mesh(mesh);
    rendering.part_fill_meshes.clear();
    for (const auto& meshes : rendering.part_rotor_meshes)
        for (const auto mesh : meshes)
            if (mesh)
                engine.destroy_primary_mesh(mesh);
    rendering.part_rotor_meshes.clear();
    rendering.part_materials.clear();
    for (const auto& [kind, mesh] : rendering.held_rod_meshes)
        engine.destroy_primary_mesh(mesh);
    rendering.held_rod_meshes.clear();
}

auto displayed_seat(std::span<const vessel_state> vessels, const character_walker_state& walker) -> std::optional<std::pair<const vessel_state*, const structure_part*>> {
    const auto vessel = std::ranges::find(vessels, walker.seat_vessel, &vessel_state::id);
    if (!walker.seat_vessel || vessel == vessels.end() || !vessel->posed)
        return std::nullopt;
    const auto part = std::ranges::find(vessel->posed->parts, walker.seat_part, &structure_part::id);
    if (part == vessel->posed->parts.end())
        return std::nullopt;
    return std::pair{&*vessel, &*part};
}
