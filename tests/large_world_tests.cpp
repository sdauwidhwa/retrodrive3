#include "engine/core/large_world.hpp"
#include "engine/graphics/camera_info.hpp"
#include "engine/graphics/pipeline_primary/mesh_simple.hpp"
#include "engine/graphics/spatial.hpp"
#include "engine/physics/physics_world.hpp"
#include "engine/scene/game_object.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <span>
#include <stdexcept>
#include <type_traits>
#include <utility>

#include <glm/ext/matrix_transform.hpp>

namespace {

auto check(bool condition, const char* expression, int line) -> void {
    if (condition)
        return;
    std::cerr << "check failed at line " << line << ": " << expression << '\n';
    std::exit(EXIT_FAILURE);
}

#define CHECK(expression) check(static_cast<bool>(expression), #expression, __LINE__)

auto near(float a, float b, float epsilon = 0.0001f) -> bool {
    return std::abs(a - b) <= epsilon;
}

auto near(glm::dvec3 a, glm::dvec3 b, double epsilon = 0.0001) -> bool {
    return glm::length(a - b) <= epsilon;
}

auto test_floating_origin() -> void {
    floating_origin origin{.cell_extent = 1024.0};
    CHECK(!origin.update({511.0, 0.0, 0.0}));
    CHECK(origin.update({513.0, -513.0, 0.0}));
    CHECK(origin.position == glm::dvec3(1024.0, -1024.0, 0.0));

    const glm::dvec3 world{1027.5, -1022.0, 9.0};
    const glm::vec3  local = origin.to_local(world);
    CHECK(local == glm::vec3(3.5f, 2.0f, 9.0f));
    CHECK(origin.to_world(local) == world);
    CHECK(origin.wz_can_localize(world));
    CHECK(!origin.wz_can_localize(glm::dvec3{std::numeric_limits<double>::max(), 0.0, 0.0}));
    CHECK(!origin.update(glm::dvec3{std::numeric_limits<double>::quiet_NaN(), 0.0, 0.0}));
}

auto test_large_anchor_transform() -> void {
    constexpr double magnitude = 1'000'000'000'000.0;
    const glm::dvec3 anchor{magnitude + 3.0, -magnitude + 4.0, magnitude - 5.0};
    const glm::dvec3 origin{magnitude, -magnitude, magnitude};
    const glm::mat4  result = world_anchor_to_render(anchor, glm::mat4{1.0f}, origin);
    CHECK(glm::vec3(result[3]) == glm::vec3(3.0f, 4.0f, -5.0f));
    CHECK(wz_world_anchor_localizable(anchor, origin));
    CHECK(!wz_world_anchor_localizable(glm::dvec3{std::numeric_limits<double>::max()}, origin));
}

auto test_bounds_and_frustum() -> void {
    glm::mat4 transform{1.0f};
    transform = glm::translate(transform, glm::vec3{2.0f, 3.0f, 4.0f});
    transform = glm::scale(transform, glm::vec3{2.0f, 3.0f, 4.0f});

    const axis_aligned_bounds transformed =
        transform_bounds({
                             .center      = {1.0f, 0.0f, 0.0f},
                             .half_extent = {2.0f, 2.0f, 2.0f}
    },
                         transform);
    CHECK(transformed.center == glm::vec3(4.0f, 3.0f, 4.0f));
    CHECK(transformed.half_extent == glm::vec3(4.0f, 6.0f, 8.0f));

    glm::mat4 shear{1.0f};
    shear[1][0] = 2.0f; // x' = x + 2y
    const axis_aligned_bounds sheared =
        transform_bounds({
                             .center      = {0.0f, 0.0f, 0.0f},
                             .half_extent = {1.0f, 2.0f, 3.0f}
    },
                         shear);
    CHECK(sheared.center == glm::vec3(0.0f));
    CHECK(sheared.half_extent == glm::vec3(5.0f, 2.0f, 3.0f));

    const view_frustum identity = view_frustum::from_render_to_clip(glm::mat4{1.0f});
    CHECK(identity.intersects({
        .center      = {0.0f, 0.0f, 0.5f},
        .half_extent = {0.0f, 0.0f, 0.0f}
    }));
    CHECK(!identity.intersects({
        .center      = {2.0f, 0.0f, 0.5f},
        .half_extent = {0.1f, 0.1f, 0.1f}
    }));
    CHECK(!identity.intersects({
        .center      = {0.0f, 0.0f, -2.0f},
        .half_extent = {0.1f, 0.1f, 0.1f }
    }));
    CHECK(!identity.intersects({
        .center      = {0.0f, 0.0f, 2.0f},
        .half_extent = {0.1f, 0.1f, 0.1f}
    }));
    CHECK(identity.intersects({})); // unbounded objects deliberately opt out

    camera_info camera;
    camera.position              = {0.0, 0.0, 0.0};
    camera.target                = {0.0, 0.0, -1.0};
    camera.near_z                = 0.1f;
    camera.far_z                 = 100.0f;
    const view_frustum reverse_z = view_frustum::from_render_to_clip(camera.render_to_clip(1.0f, {}));
    CHECK(reverse_z.intersects({
        .center      = {0.0f, 0.0f, -1.0f},
        .half_extent = {0.1f, 0.1f, 0.1f }
    }));
    CHECK(!reverse_z.intersects({
        .center      = {2.0f, 0.0f, -1.0f},
        .half_extent = {0.1f, 0.1f, 0.1f }
    }));
    CHECK(!reverse_z.intersects({
        .center      = {0.0f, 0.0f, 1.0f},
        .half_extent = {0.1f, 0.1f, 0.1f}
    }));
    CHECK(!reverse_z.intersects({
        .center      = {0.0f, 0.0f, -101.0f},
        .half_extent = {0.1f, 0.1f, 0.1f   }
    }));
}

auto test_packed_primary_vertex_contract() -> void {
    static_assert(std::is_trivially_copyable_v<primary_meshing_simple_vertex>);
    primary_meshing_simple_vertex     vertex;
    const std::array<std::uint8_t, 4> opaque_white{255, 255, 255, 255};
    CHECK(vertex.tint_rgba8 == opaque_white);
    CHECK(vertex.material_slot == k_primary_material_from_object);
    CHECK(offsetof(primary_meshing_simple_vertex, tint_rgba8) < offsetof(primary_meshing_simple_vertex, material_slot));

    std::array<primary_meshing_simple_vertex, 3> triangle{};
    CHECK(validate_primary_mesh_cpu(triangle) == primary_mesh_validation_error::none);

    const handle_primary_pbr_material material{.index = 7, .generation = 1};
    for (primary_meshing_simple_vertex& triangle_vertex : triangle)
        triangle_vertex.material_slot = static_cast<std::uint16_t>(material.index);
    CHECK(validate_primary_mesh_cpu(triangle) == primary_mesh_validation_error::unpinned_material_slot);

    const std::array dependencies{material};
    CHECK(validate_primary_mesh_cpu(triangle, {}, dependencies) == primary_mesh_validation_error::none);
    triangle[2].material_slot = k_primary_material_from_object;
    CHECK(validate_primary_mesh_cpu(triangle, {}, dependencies) == primary_mesh_validation_error::mixed_triangle_materials);
    triangle[2].material_slot = static_cast<std::uint16_t>(material.index);
    triangle[0].position.x    = std::numeric_limits<float>::quiet_NaN();
    CHECK(validate_primary_mesh_cpu(triangle, {}, dependencies) == primary_mesh_validation_error::nonfinite_vertex_attribute);
}

auto test_large_world_camera() -> void {
    constexpr double magnitude = 1'000'000'000'000.0;
    camera_info      camera;
    camera.position        = {magnitude + 2.0, magnitude + 3.0, magnitude + 4.0};
    camera.target          = {magnitude + 2.0, magnitude + 3.0, magnitude + 3.0};
    const glm::mat4 matrix = camera.render_to_clip(16.0f / 9.0f, glm::dvec3{magnitude});
    for (int column = 0; column < 4; ++column) {
        for (int row = 0; row < 4; ++row)
            CHECK(std::isfinite(matrix[column][row]));
    }
    CHECK(camera.position_relative_to(glm::dvec3{magnitude}) == glm::vec3(2.0f, 3.0f, 4.0f));
}

auto test_localized_physics_and_gradient_gravity() -> void {
    constexpr double magnitude = 1'000'000'000'000.0;
    physics_world    physics;
    CHECK(physics.initialize({0.0f, 0.0f, 0.0f}, glm::dvec3{magnitude, magnitude, magnitude}));

    auto                    shape = make_cylinder_shape(0.5f, 0.5f);
    const glm::dvec3        position_a{magnitude - 2.0, magnitude + 4.0, magnitude};
    const glm::dvec3        position_b{magnitude + 2.0, magnitude + 4.0, magnitude};
    const handle_rigid_body body_a =
        physics.create_rigid_body_world(shape.get(), 1.0f, position_a, glm::quat{1.0f, 0.0f, 0.0f, 0.0f});
    const handle_rigid_body body_b =
        physics.create_rigid_body_world(shape.get(), 7.0f, position_b, glm::quat{1.0f, 0.0f, 0.0f, 0.0f});
    CHECK(body_a);
    CHECK(body_b);
    CHECK(!physics.set_density_gradient_gravity_field(
        [](const glm::dvec3&) { return glm::dvec3{0.0, -3.0, 0.0}; },
        -2.0));
    CHECK(physics.set_density_gradient_gravity_field(
        [](const glm::dvec3&) { return glm::dvec3{0.0, -3.0, 0.0}; },
        2.0));
    CHECK(near(physics.gravity_at_world_position(position_a), glm::dvec3{0.0, -6.0, 0.0}));

    bool rejected_invalid_snapshot{false};
    try {
        physics.set_gravity_field([](const glm::dvec3&) {
            return glm::dvec3{0.0, std::numeric_limits<double>::quiet_NaN(), 0.0};
        });
    } catch (const std::domain_error&) {
        rejected_invalid_snapshot = true;
    }
    CHECK(rejected_invalid_snapshot);
    CHECK(near(physics.gravity_at_world_position(position_a), glm::dvec3{0.0, -6.0, 0.0}));

    for (int step = 0; step < 30; ++step)
        physics.step(1.0f / 60.0f);
    const glm::dvec3 moved_a = physics.get_world_transform(body_a).position;
    const glm::dvec3 moved_b = physics.get_world_transform(body_b).position;
    CHECK(moved_a.y < position_a.y);
    CHECK(near(static_cast<float>(moved_a.y - position_a.y), static_cast<float>(moved_b.y - position_b.y), 0.001f));

    CHECK(physics.rebase_world_origin(glm::dvec3{magnitude + 4096.0, magnitude, magnitude}));
    CHECK(near(physics.get_world_transform(body_a).position, moved_a, 0.001));
    CHECK(near(physics.get_world_transform(body_b).position, moved_b, 0.001));
    CHECK(!physics.rebase_world_origin(glm::dvec3{std::numeric_limits<double>::quiet_NaN(), 0.0, 0.0}));

    physics.destroy(body_a);
    physics.destroy(body_b);
}

auto ground_quad(glm::dvec3 world_position) -> static_triangle_mesh_collision_desc {
    static const std::array vertices{
        glm::vec3{-10.0f, 0.0f, -10.0f},
        glm::vec3{10.0f,  0.0f, -10.0f},
        glm::vec3{10.0f,  0.0f, 10.0f },
        glm::vec3{-10.0f, 0.0f, 10.0f },
    };
    static const std::array<std::uint32_t, 6> indices{0, 2, 1, 0, 3, 2};
    return {
        .vertices       = vertices,
        .indices        = indices,
        .world_position = world_position,
    };
}

auto test_prepared_static_mesh_collider_contact_and_wake() -> void {
    constexpr double magnitude = 1'000'000'000'000.0;
    physics_world    physics;
    CHECK(physics.initialize({0.0f, -10.0f, 0.0f}, glm::dvec3{magnitude}));

    const static_triangle_mesh_collision_desc ground    = ground_quad(glm::dvec3{magnitude});
    auto                                       prepared = physics_world::prepare_static_triangle_mesh_collision(ground);
    CHECK(prepared);
    const handle_static_triangle_mesh_collision collider = physics.create_static_triangle_mesh_collision(std::move(prepared));
    CHECK(collider);

    auto                    shape = make_cylinder_shape(0.5f, 0.5f);
    const handle_rigid_body body  = physics.create_rigid_body_world(
        shape.get(),
        1.0f,
        glm::dvec3{magnitude, magnitude + 3.0, magnitude},
        glm::quat{1.0f, 0.0f, 0.0f, 0.0f});
    CHECK(body);
    for (int step = 0; step < 240; ++step)
        physics.step(1.0f / 120.0f);
    const double resting_height = physics.get_world_transform(body).position.y - magnitude;
    CHECK(resting_height > 0.4 && resting_height < 0.7);

    CHECK(physics.replace_static_triangle_mesh_collision(
        collider,
        physics_world::prepare_static_triangle_mesh_collision(ground)));
    static_triangle_mesh_collision_desc invalid          = ground;
    auto                                invalid_vertices = std::array{
        glm::vec3{std::numeric_limits<float>::quiet_NaN(), 0.0f, -10.0f},
        glm::vec3{10.0f,                                   0.0f, -10.0f},
        glm::vec3{10.0f,                                   0.0f, 10.0f },
        glm::vec3{-10.0f,                                  0.0f, 10.0f },
    };
    invalid.vertices = invalid_vertices;
    CHECK(!physics_world::prepare_static_triangle_mesh_collision(invalid));
    CHECK(!physics.replace_static_triangle_mesh_collision(collider, invalid));

    physics.destroy(collider);
    physics.destroy(body);

    physics_world wake_world;
    CHECK(wake_world.initialize({0.0f, 0.0f, 0.0f}));
    const handle_rigid_body sleeping_body = wake_world.create_rigid_body(
        shape.get(),
        1.0f,
        {0.0f, 0.0f, 0.0f},
        glm::quat{1.0f, 0.0f, 0.0f, 0.0f});
    CHECK(sleeping_body);
    for (int step = 0; step < 240; ++step)
        wake_world.step(1.0f / 60.0f);
    CHECK(!wake_world.wz_active(sleeping_body));
    const handle_static_triangle_mesh_collision wake_collider =
        wake_world.create_static_triangle_mesh_collision(ground_quad({}));
    CHECK(wake_collider);
    CHECK(wake_world.wz_active(sleeping_body));
    wake_world.destroy(wake_collider);
    wake_world.destroy(sleeping_body);
}

auto test_physics_input_guards() -> void {
    physics_world physics;
    CHECK(!physics.initialize(
        {0.0f, std::numeric_limits<float>::quiet_NaN(), 0.0f},
        {}));
    CHECK(physics.initialize({0.0f, 0.0f, 0.0f}));
    CHECK(!physics.set_uniform_gravity({0.0, std::numeric_limits<double>::infinity(), 0.0}));

    auto shape = make_cylinder_shape(0.5f, 0.5f);
    CHECK(!physics.create_rigid_body_world(
        shape.get(),
        1.0f,
        glm::dvec3{std::numeric_limits<double>::max(), 0.0, 0.0},
        glm::quat{1.0f, 0.0f, 0.0f, 0.0f}));
    CHECK(!physics.create_rigid_body(
        shape.get(),
        -1.0f,
        {},
        glm::quat{1.0f, 0.0f, 0.0f, 0.0f}));
}

auto test_anchored_transform_tree() -> void {
    game_object_registry objects;
    constexpr double     magnitude = 1'000'000'000'000.0;
    transform            root_local;
    root_local.translation        = {2.0f, 0.0f, 0.0f};
    const handle_game_object root = objects.create(root_local, {}, glm::dvec3{magnitude, 0.0, 0.0});

    transform child_local;
    child_local.translation        = {3.0f, 0.0f, 0.0f};
    const handle_game_object child = objects.create(child_local, root, glm::dvec3{-magnitude, 0.0, 0.0});
    objects.tick();

    CHECK(objects.get(root)->world_anchor == glm::dvec3(magnitude, 0.0, 0.0));
    CHECK(objects.get(child)->world_anchor == objects.get(root)->world_anchor);
    CHECK(glm::vec3(objects.get(child)->object_to_anchor[3]) == glm::vec3(5.0f, 0.0f, 0.0f));
    CHECK(objects.world_position(child) == glm::dvec3(magnitude + 5.0, 0.0, 0.0));

    render_scene scene;
    objects.get(root)->render_primary = scene.create_primary({});
    objects.snapshot_previous_transforms();
    transform moved_root   = root_local;
    moved_root.translation = {4.0f, 0.0f, 0.0f};
    objects.set_local_transform(root, moved_root);
    objects.set_world_anchor(root, glm::dvec3{magnitude + 1024.0, 0.0, 0.0});
    objects.tick();
    objects.sync_render_transforms(scene, 0.5f);
    const rendered_object_primary* rendered = scene.get(objects.get(root)->render_primary);
    CHECK(rendered);
    CHECK(rendered->world_anchor == glm::dvec3(magnitude + 512.0, 0.0, 0.0));
    CHECK(glm::vec3(rendered->local_to_anchor[3]) == glm::vec3(3.0f, 0.0f, 0.0f));

    objects.set_world_anchor(root, glm::dvec3{magnitude + 2048.0, 0.0, 0.0}, transform_change_kind::teleport);
    objects.tick();
    CHECK(objects.get(child)->world_anchor == objects.get(root)->world_anchor);
}

} // namespace

auto main() -> int {
    test_floating_origin();
    test_large_anchor_transform();
    test_bounds_and_frustum();
    test_packed_primary_vertex_contract();
    test_large_world_camera();
    test_localized_physics_and_gradient_gravity();
    test_prepared_static_mesh_collider_contact_and_wake();
    test_physics_input_guards();
    test_anchored_transform_tree();
    return EXIT_SUCCESS;
}
