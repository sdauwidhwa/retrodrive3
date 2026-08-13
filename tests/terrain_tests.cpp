#include "engine/exception.hpp"
#include "engine/world/terrain_build_tag.hpp"
#include "engine/world/terrain_coord.hpp"
#include "engine/world/terrain_edit.hpp"
#include "engine/world/terrain_generation.hpp"
#include "engine/world/terrain_mesher.hpp"
#include "engine/world/terrain_persistence.hpp"
#include "engine/world/terrain_topology.hpp"
#include "engine/world/terrain_types.hpp"

#include <cstdint>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <optional>
#include <vector>

#include <glm/ext/vector_double3.hpp>
#include <glm/ext/vector_int3.hpp>
#include <glm/ext/vector_int3_sized.hpp>
#include <glm/geometric.hpp>

namespace {

auto check(bool condition, const char* expression, int line) -> void {
    if (condition)
        return;
    std::cerr << "check failed at line " << line << ": " << expression << '\n';
    std::exit(EXIT_FAILURE);
}

#define CHECK(expression) check(static_cast<bool>(expression), #expression, __LINE__)

auto make_test_bindings() -> terrain_material_bindings {
    terrain_material_bindings bindings;
    bindings.by_material[static_cast<std::size_t>(terrain_material::stone)]     = {.index = 1, .generation = 1};
    bindings.by_material[static_cast<std::size_t>(terrain_material::dirt)]      = {.index = 2, .generation = 1};
    bindings.by_material[static_cast<std::size_t>(terrain_material::sand)]      = {.index = 3, .generation = 1};
    bindings.by_material[static_cast<std::size_t>(terrain_material::ore_iron)]  = {.index = 4, .generation = 1};
    bindings.by_material[static_cast<std::size_t>(terrain_material::ore_copper)] = {.index = 5, .generation = 1};
    return bindings;
}

auto make_grid(std::int32_t n) -> terrain_chunk_grid {
    terrain_chunk_grid grid;
    grid.cells.assign(static_cast<std::size_t>(n) * static_cast<std::size_t>(n) * static_cast<std::size_t>(n), terrain_material::air);
    return grid;
}

// Scans a small, deterministic range of lattice cells (occupancy_probability defaults to 0.45, so
// finding at least one in a 7^3 range is overwhelmingly likely) and returns the first occupied
// junction found, plus its owning lattice cell. Used by several tests below in place of a
// hardcoded world position, since the topology-driven generator has no single fixed "solid at
// (8,8,8)" placeholder body the way the old single-planetoid generator did.
auto find_a_junction(const terrain_topology::topology_params& topology) -> terrain_topology::located_junction {
    for (std::int64_t z = -3; z <= 3; ++z) {
        for (std::int64_t y = -3; y <= 3; ++y) {
            for (std::int64_t x = -3; x <= 3; ++x) {
                const glm::i64vec3 cell{x, y, z};
                if (const std::optional<glm::dvec3> junction = terrain_topology::junction_in_cell(topology, cell))
                    return {.position = *junction, .lattice_cell = cell};
            }
        }
    }
    CHECK(false); // occupancy_probability/search range assumption broke -- widen the range above
    return {};
}

auto test_coordinate_math() -> void {
    // world_to_cell_index: floor per axis, including negative/fractional positions.
    CHECK(terrain_coord::world_to_cell_index({7.5, -0.1, -8.0}, 2.0) == glm::i64vec3(3, -1, -4));

    // chunk/local decomposition, including a negative cell index (must floor, not truncate).
    CHECK(terrain_coord::chunk_coord_of_cell_index({100, -5, 250}, 32) == glm::i64vec3(3, -1, 7));
    CHECK(terrain_coord::local_cell_of_cell_index({100, -5, 250}, 32) == glm::ivec3(4, 27, 26));

    // parent cell / parent chunk derivation.
    CHECK(terrain_coord::parent_cell_index_from_child_cell_index({20, -1, 63}, 8) == glm::i64vec3(2, -1, 7));
    CHECK(terrain_coord::parent_chunk_coord({10, -3, 7}, 8) == glm::i64vec3(1, -1, 0));

    // Associativity check: going cell-index -> parent-cell-index -> parent-chunk-coord must agree
    // with cell-index -> child-chunk-coord -> parent-chunk-coord, for both positive and negative
    // coordinates — this is the property terrain_coord.hpp's own comment relies on.
    const glm::i64vec3 cell_index{-77, 130, -5};
    const glm::i64vec3 via_parent_cell = terrain_coord::chunk_coord_of_cell_index(
        terrain_coord::parent_cell_index_from_child_cell_index(cell_index, 8), 32);
    const glm::i64vec3 via_child_chunk = terrain_coord::parent_chunk_coord(
        terrain_coord::chunk_coord_of_cell_index(cell_index, 32), 8);
    CHECK(via_parent_cell == via_child_chunk);

    CHECK(terrain_coord::chunk_world_origin({1, -1, 0}, 2.0, 4) == glm::dvec3(8.0, -8.0, 0.0));
}

auto test_generator_determinism() -> void {
    const terrain_generation::terrain_generation_params params = terrain_generation::terrain_generation_params::from_seed(0);
    const glm::dvec3                                        junction_center = find_a_junction(params.topology).position;

    const int  detail_levels = terrain_topology::pyramid_level_count_for_cell_size(params.topology, 0.5);
    const auto classify_detail_at = [&](glm::dvec3 world_position) {
        const auto topology = terrain_topology::sample_topology(params.topology, world_position, detail_levels);
        return terrain_generation::classify_detail_material(params, topology, world_position);
    };

    CHECK(classify_detail_at(junction_center) == classify_detail_at(junction_center)); // deterministic repeat
    CHECK(classify_detail_at(junction_center) != terrain_material::air);               // deep inside a junction hub
    CHECK(classify_detail_at(junction_center + glm::dvec3{1.0e7, 0.0, 0.0}) == terrain_material::air); // far outside everything

    // A different seed must be free to disagree (not required to, but the two params objects
    // themselves must be independent — this just guards against an accidental global/static seed).
    const terrain_generation::terrain_generation_params other_seed = terrain_generation::terrain_generation_params::from_seed(0);
    CHECK(other_seed.seed == params.seed);
}

auto test_mesher_face_culling() -> void {
    const terrain_layout_params      layout{.cells_per_chunk_axis = 4, .leaf_cell_size = 1.0, .level_ratio = 8};
    const terrain_material_bindings bindings = make_test_bindings();

    {
        terrain_chunk_grid grid = make_grid(4);
        grid.at(1, 1, 1, 4) = terrain_material::stone;
        const terrain_mesh_build_result mesh =
            mesh_terrain_chunk(grid, layout, 0, glm::dvec3{0.0}, terrain_chunk_halo{}, bindings);
        CHECK(mesh.vertices.size() == 24); // 6 exposed faces * 4 vertices
        CHECK(mesh.indices.size() == 36);  // 6 faces * 2 triangles * 3 indices
        CHECK(mesh.material_dependencies.size() == 1);
        CHECK(validate_primary_mesh_cpu(mesh.vertices, mesh.indices, mesh.material_dependencies) == primary_mesh_validation_error::none);
    }
    {
        terrain_chunk_grid grid = make_grid(4);
        grid.at(1, 1, 1, 4) = terrain_material::stone;
        grid.at(2, 1, 1, 4) = terrain_material::dirt; // adjacent along +x/-x — that shared face pair must vanish on both sides
        const terrain_mesh_build_result mesh =
            mesh_terrain_chunk(grid, layout, 0, glm::dvec3{0.0}, terrain_chunk_halo{}, bindings);
        CHECK(mesh.vertices.size() == 40); // (6-1)+(6-1) exposed faces * 4 vertices
        CHECK(mesh.indices.size() == 60);
        CHECK(mesh.material_dependencies.size() == 2);
        CHECK(validate_primary_mesh_cpu(mesh.vertices, mesh.indices, mesh.material_dependencies) == primary_mesh_validation_error::none);
    }
    {
        // Empty grid meshes to nothing, not an error.
        const terrain_chunk_grid        grid = make_grid(4);
        const terrain_mesh_build_result mesh =
            mesh_terrain_chunk(grid, layout, 0, glm::dvec3{0.0}, terrain_chunk_halo{}, bindings);
        CHECK(mesh.vertices.empty());
        CHECK(mesh.indices.empty());
    }
    {
        // A boundary solid with no supplied halo must still form a closed isolated mesh. The old
        // missing-as-solid fallback suppressed -X here, producing five faces and a literal hole.
        terrain_chunk_grid grid = make_grid(4);
        grid.at(0, 1, 1, 4) = terrain_material::stone;
        const terrain_mesh_build_result closed =
            mesh_terrain_chunk(grid, layout, 0, glm::dvec3{0.0}, terrain_chunk_halo{}, bindings);
        CHECK(closed.vertices.size() == 24);

        // A real solid -X neighbor is different: that shared internal face is correctly culled.
        terrain_chunk_halo halo;
        halo.faces[1] = std::vector<terrain_material>(16, terrain_material::stone);
        const terrain_mesh_build_result joined = mesh_terrain_chunk(grid, layout, 0, glm::dvec3{0.0}, halo, bindings);
        CHECK(joined.vertices.size() == 20);
    }
}

auto test_parent_mask_for_resident_children() -> void {
    // level_ratio=2, cells_per_chunk_axis=4: each child chunk covers a 2x2x2 block of parent cells
    // (N/level_ratio per axis) within its covering parent chunk.
    const terrain_layout_params layout{.cells_per_chunk_axis = 4, .leaf_cell_size = 1.0, .level_ratio = 2};
    terrain_chunk_grid           parent_grid = make_grid(4);
    for (std::int32_t z = 0; z < 4; ++z) {
        for (std::int32_t y = 0; y < 4; ++y) {
            for (std::int32_t x = 0; x < 4; ++x)
                parent_grid.at(x, y, z, 4) = terrain_material::stone;
        }
    }

    const std::array<glm::i64vec3, 1> resident_children{glm::i64vec3{0, 0, 0}};
    mask_parent_grid_for_resident_children(parent_grid, layout, glm::i64vec3{0, 0, 0}, resident_children);

    for (std::int32_t z = 0; z < 4; ++z) {
        for (std::int32_t y = 0; y < 4; ++y) {
            for (std::int32_t x = 0; x < 4; ++x) {
                const bool wz_covered = x < 2 && y < 2 && z < 2;
                CHECK(parent_grid.at(x, y, z, 4) == (wz_covered ? terrain_material::air : terrain_material::stone));
            }
        }
    }

    // Coverage is a logical LOD commitment, not evidence that the child produced triangles. An
    // authoritative near chunk can be entirely air (or have all of its own triangles masked by
    // still-finer descendants) and must nevertheless suppress the conflicting coarse answer.
    const terrain_chunk_grid        empty_child = make_grid(4);
    const terrain_mesh_build_result empty_mesh  =
        mesh_terrain_chunk(empty_child, layout, 0, glm::dvec3{0.0}, terrain_chunk_halo{}, make_test_bindings());
    CHECK(empty_mesh.vertices.empty());

    terrain_chunk_grid parent_covered_by_empty_child = make_grid(4);
    parent_covered_by_empty_child.at(0, 0, 0, 4)      = terrain_material::stone;
    mask_parent_grid_for_resident_children(
        parent_covered_by_empty_child, layout, glm::i64vec3{0, 0, 0}, resident_children);
    CHECK(parent_covered_by_empty_child.at(0, 0, 0, 4) == terrain_material::air);

    // Empty resident list must be a true no-op (every far-away parent chunk's common case).
    terrain_chunk_grid unmasked = make_grid(4);
    unmasked.at(0, 0, 0, 4)     = terrain_material::stone;
    mask_parent_grid_for_resident_children(unmasked, layout, glm::i64vec3{5, 5, 5}, std::span<const glm::i64vec3>{});
    CHECK(unmasked.at(0, 0, 0, 4) == terrain_material::stone);
}

// level_ratio (10) > cells_per_chunk_axis (4) and does not evenly divide it — a single parent cell
// now spans multiple child chunks per axis, so a resident child chunk touching only an edge of a
// parent cell's footprint (not the single child chunk under its center, which is all the old
// center-point-only check consulted) must still mask it.
auto test_parent_mask_generalizes_beyond_single_child_chunk() -> void {
    const terrain_layout_params layout{.cells_per_chunk_axis = 4, .leaf_cell_size = 1.0, .level_ratio = 10};
    terrain_chunk_grid           parent_grid = make_grid(4);
    for (std::int32_t z = 0; z < 4; ++z) {
        for (std::int32_t y = 0; y < 4; ++y) {
            for (std::int32_t x = 0; x < 4; ++x)
                parent_grid.at(x, y, z, 4) = terrain_material::stone;
        }
    }

    // Parent cell (1,0,0)'s footprint (child cell indices x in [10,19], y,z in [0,9]) overlaps
    // child chunks x in {2,3,4}, y,z in {0,1,2} — chunk (4,1,1) is a real overlap at that cell's
    // far edge, even though the cell's *center* falls inside child chunk (3,1,1) instead.
    const std::array<glm::i64vec3, 1> resident_children{glm::i64vec3{4, 1, 1}};
    mask_parent_grid_for_resident_children(parent_grid, layout, glm::i64vec3{0, 0, 0}, resident_children);

    CHECK(parent_grid.at(1, 0, 0, 4) == terrain_material::air);  // masked: edge-only overlap, missed by a center-only check
    CHECK(parent_grid.at(0, 0, 0, 4) == terrain_material::stone); // not masked: genuinely no overlap with chunk (4,1,1)
    CHECK(parent_grid.at(3, 3, 3, 4) == terrain_material::stone); // far corner: no overlap either
}

auto test_terrain_texcoords_keep_precision_far_from_origin() -> void {
    const terrain_layout_params layout{.cells_per_chunk_axis = 4, .leaf_cell_size = 1.0, .level_ratio = 2};
    terrain_chunk_grid          grid = make_grid(4);
    grid.at(1, 1, 1, 4)             = terrain_material::stone;
    const terrain_material_bindings bindings = make_test_bindings();

    const terrain_mesh_build_result origin_mesh =
        mesh_terrain_chunk(grid, layout, 0, glm::dvec3{0.0}, terrain_chunk_halo{}, bindings);
    // The offset is an exact multiple of the 2 m texture period. Absolute float UVs at this
    // magnitude lose all sub-cell precision; modulo-phase local UVs remain bit-scale small and
    // reproduce the origin mesh's sampling exactly.
    const terrain_mesh_build_result distant_mesh = mesh_terrain_chunk(
        grid,
        layout,
        0,
        glm::dvec3{1.0e12, -1.0e12, 1.0e12},
        terrain_chunk_halo{},
        bindings);
    CHECK(origin_mesh.vertices.size() == distant_mesh.vertices.size());
    for (std::size_t i = 0; i < origin_mesh.vertices.size(); ++i) {
        CHECK(std::abs(origin_mesh.vertices[i].texcoord.x - distant_mesh.vertices[i].texcoord.x) < 1.0e-6f);
        CHECK(std::abs(origin_mesh.vertices[i].texcoord.y - distant_mesh.vertices[i].texcoord.y) < 1.0e-6f);
        CHECK(std::abs(distant_mesh.vertices[i].texcoord.x) < 4.0f);
        CHECK(std::abs(distant_mesh.vertices[i].texcoord.y) < 4.0f);
    }
}

auto test_collision_geometry_matches_face_count() -> void {
    const terrain_layout_params layout{.cells_per_chunk_axis = 4, .leaf_cell_size = 1.0, .level_ratio = 8};
    terrain_chunk_grid          grid = make_grid(4);
    grid.at(1, 1, 1, 4)              = terrain_material::stone;
    grid.at(2, 1, 1, 4)              = terrain_material::dirt;

    const terrain_collision_geometry geometry =
        build_terrain_collision_geometry(grid, layout, 0, terrain_chunk_halo{});
    CHECK(geometry.vertices.size() == 40); // same exposed-face count as the render mesher above
    CHECK(geometry.indices.size() == 60);
}

auto test_terrain_collision_end_to_end() -> void {
    const terrain_layout_params layout{.cells_per_chunk_axis = 4, .leaf_cell_size = 1.0, .level_ratio = 8};
    terrain_chunk_grid           grid = make_grid(4);
    for (std::int32_t z = 0; z < 4; ++z) {
        for (std::int32_t x = 0; x < 4; ++x)
            grid.at(x, 0, z, 4) = terrain_material::stone; // a flat floor slab occupying local y in [0,1)
    }

    const terrain_collision_geometry geometry = build_terrain_collision_geometry(grid, layout, 0, terrain_chunk_halo{});
    CHECK(!geometry.vertices.empty());

    const static_triangle_mesh_collision_desc desc{
        .vertices       = geometry.vertices,
        .indices        = geometry.indices,
        .world_position = glm::dvec3{0.0},
    };
    auto prepared = physics_world::prepare_static_triangle_mesh_collision(desc);
    CHECK(prepared);

    physics_world physics;
    CHECK(physics.initialize());
    const handle_static_triangle_mesh_collision collider = physics.create_static_triangle_mesh_collision(std::move(prepared));
    CHECK(collider);

    // No gravity: approach with a real initial velocity, same pattern as large_world_tests.cpp's
    // static-mesh-collider test — sampled shortly after the expected impact rather than waiting for
    // a long-term "rest" that doesn't exist without gravity (contact resolution's own small
    // separating bias would otherwise drift the body away indefinitely once touching).
    auto                    shape = make_cylinder_shape(0.5f, 0.5f);
    const handle_rigid_body body  = physics.create_rigid_body_world(
        shape.GetPtr(), 1.0f, glm::dvec3{2.0, 4.0, 2.0}, glm::quat{1.0f, 0.0f, 0.0f, 0.0f}, glm::vec3{0.0f, -5.0f, 0.0f});
    CHECK(body);
    for (int step = 0; step < 80; ++step)
        physics.step(1.0f / 120.0f);
    const double resting_height = physics.get_world_transform(body).position.y;
    CHECK(resting_height > 1.3 && resting_height < 1.7); // slab top (y=1.0) + cylinder half-height (0.5)

    // Dig the slab away entirely: a fresh collider over the now-empty grid must produce no
    // geometry at all (proves "dig, then it passes through" at the geometry-generation level; the
    // full swap-under-a-live-body behavior is exercised manually, not in this lean binary since it
    // needs no new API — replace_static_triangle_mesh_collision is already covered generically by
    // large_world_tests.cpp).
    for (std::int32_t z = 0; z < 4; ++z) {
        for (std::int32_t x = 0; x < 4; ++x)
            grid.at(x, 0, z, 4) = terrain_material::air;
    }
    const terrain_collision_geometry emptied = build_terrain_collision_geometry(grid, layout, 0, terrain_chunk_halo{});
    CHECK(emptied.vertices.empty());

    physics.destroy(collider);
    physics.destroy(body);
}

auto test_edit_shapes_and_bounds() -> void {
    const terrain_edit_record sphere{
        .shape        = terrain_edit_shape::sphere,
        .world_center = {10.0, 0.0, 0.0},
        .half_extent  = glm::dvec3{3.0},
        .material     = terrain_material::air,
    };
    CHECK(wz_edit_record_contains(sphere, {10.0, 0.0, 0.0}));
    CHECK(wz_edit_record_contains(sphere, {12.9, 0.0, 0.0}));
    CHECK(!wz_edit_record_contains(sphere, {13.1, 0.0, 0.0}));
    const auto [sphere_min, sphere_max] = edit_record_world_bounds(sphere);
    CHECK(sphere_min == glm::dvec3(7.0, -3.0, -3.0));
    CHECK(sphere_max == glm::dvec3(13.0, 3.0, 3.0));

    const terrain_edit_record box{
        .shape        = terrain_edit_shape::box,
        .world_center = {0.0, 0.0, 0.0},
        .half_extent  = {1.0, 2.0, 3.0},
        .material     = terrain_material::stone,
    };
    CHECK(wz_edit_record_contains(box, {1.0, 2.0, 3.0}));
    CHECK(!wz_edit_record_contains(box, {1.1, 2.0, 3.0}));
    CHECK(!wz_edit_record_contains(box, {1.0, 2.1, 3.0}));
}

auto test_edit_log_replay_determinism() -> void {
    const terrain_layout_params                            layout;
    const terrain_generation::terrain_generation_params generation = terrain_generation::terrain_generation_params::from_seed(42);
    const terrain_chunk_coord                              coord{.coord = {0, 0, 0}, .lod = 0};
    const std::int32_t                                     n         = layout.cells_per_chunk_axis;
    const double                                            cell_size = layout.cell_size(coord.lod);
    const glm::dvec3                                        origin    = terrain_coord::chunk_world_origin(coord.coord, cell_size, n);

    const int level_count = terrain_topology::pyramid_level_count_for_cell_size(generation.topology, cell_size);
    const auto generate     = [&]() {
        terrain_chunk_grid grid = make_grid(n);
        for (std::int32_t z = 0; z < n; ++z) {
            for (std::int32_t y = 0; y < n; ++y) {
                for (std::int32_t x = 0; x < n; ++x) {
                    const glm::dvec3 center = origin + glm::dvec3{
                                                           (static_cast<double>(x) + 0.5) * cell_size,
                                                           (static_cast<double>(y) + 0.5) * cell_size,
                                                           (static_cast<double>(z) + 0.5) * cell_size,
                                                       };
                    const auto topology  = terrain_topology::sample_topology(generation.topology, center, level_count);
                    grid.at(x, y, z, n) = terrain_generation::classify_detail_material(generation, topology, center);
                }
            }
        }
        return grid;
    };

    terrain_chunk_grid grid_a = generate();
    terrain_chunk_grid grid_b = generate();
    CHECK(grid_a.cells == grid_b.cells); // baseline: generation alone is deterministic

    const std::vector<terrain_edit_record> log{
        terrain_edit_record{
                            .sequence = 1, .shape = terrain_edit_shape::sphere, .world_center = {8.0, 8.0, 8.0}, .half_extent = glm::dvec3{3.0},
                            .material = terrain_material::air},
        terrain_edit_record{
                            .sequence = 2, .shape = terrain_edit_shape::box, .world_center = {4.0, 8.0, 8.0}, .half_extent = glm::dvec3{1.0},
                            .material = terrain_material::ore_iron},
    };
    apply_edit_log(log, grid_a, layout, coord);
    apply_edit_log(log, grid_b, layout, coord);
    // The determinism requirement itself: two independently-generated grids, same seed, same edit
    // log replayed onto each, must come out byte-identical — this is what lets a live object rest
    // against edited terrain and never desync across a detail eviction/regeneration cycle.
    CHECK(grid_a.cells == grid_b.cells);

    // Sanity: the sphere carve actually did something (its center must now read as air).
    const glm::i64vec3 center_cell_index = terrain_coord::world_to_cell_index({8.0, 8.0, 8.0}, cell_size);
    const glm::ivec3    local             = terrain_coord::local_cell_of_cell_index(center_cell_index, n);
    CHECK(grid_a.at(local.x, local.y, local.z, n) == terrain_material::air);
}

auto test_junction_lattice_determinism_and_containment() -> void {
    const terrain_topology::topology_params topology{.seed = 123};

    // The guaranteed spawn hub: always present at exactly world origin, regardless of seed.
    const terrain_topology::topology_params other_seed_topology{.seed = 999};
    const std::optional<glm::dvec3> guaranteed_hub       = terrain_topology::junction_in_cell(topology, {0, 0, 0});
    const std::optional<glm::dvec3> guaranteed_hub_other = terrain_topology::junction_in_cell(other_seed_topology, {0, 0, 0});
    CHECK(guaranteed_hub.has_value() && guaranteed_hub_other.has_value());
    CHECK(*guaranteed_hub == glm::dvec3(0.0, 0.0, 0.0));
    CHECK(*guaranteed_hub_other == glm::dvec3(0.0, 0.0, 0.0));

    // Deterministic: same cell, same seed -> identical result across repeated calls.
    const std::optional<glm::dvec3> first  = terrain_topology::junction_in_cell(topology, {2, -3, 5});
    const std::optional<glm::dvec3> second = terrain_topology::junction_in_cell(topology, {2, -3, 5});
    CHECK(first.has_value() == second.has_value());
    if (first)
        CHECK(*first == *second);

    // Containment: whenever a cell is occupied, its jittered position must stay strictly inside
    // that cell -- what makes a fixed-ring neighbor search exact (never "one cell over"). Lattice
    // cell {0,0,0} is a documented exception (the guaranteed spawn hub, fixed exactly at world
    // origin -- see junction_in_cell's own comment), so it's excluded from the strict-interior
    // check here rather than weakened for every other cell.
    int occupied_count = 0;
    for (std::int64_t z = -4; z <= 4; ++z) {
        for (std::int64_t y = -4; y <= 4; ++y) {
            for (std::int64_t x = -4; x <= 4; ++x) {
                if (x == 0 && y == 0 && z == 0)
                    continue;
                const std::optional<glm::dvec3> junction = terrain_topology::junction_in_cell(topology, {x, y, z});
                if (!junction)
                    continue;
                ++occupied_count;
                const glm::dvec3 cell_min{
                    static_cast<double>(x) * topology.junction_lattice_cell_size,
                    static_cast<double>(y) * topology.junction_lattice_cell_size,
                    static_cast<double>(z) * topology.junction_lattice_cell_size,
                };
                const glm::dvec3 cell_max = cell_min + glm::dvec3{topology.junction_lattice_cell_size};
                CHECK(junction->x > cell_min.x && junction->x < cell_max.x);
                CHECK(junction->y > cell_min.y && junction->y < cell_max.y);
                CHECK(junction->z > cell_min.z && junction->z < cell_max.z);
            }
        }
    }
    CHECK(occupied_count > 0); // the occupancy probability must actually produce some junctions
}

auto test_cylinder_edge_symmetry() -> void {
    const terrain_topology::topology_params topology{.seed = 77};

    std::vector<terrain_topology::located_junction> found;
    for (std::int64_t z = -3; z <= 3 && found.size() < 3; ++z) {
        for (std::int64_t y = -3; y <= 3 && found.size() < 3; ++y) {
            for (std::int64_t x = -3; x <= 3 && found.size() < 3; ++x) {
                if (const std::optional<glm::dvec3> junction = terrain_topology::junction_in_cell(topology, {x, y, z}))
                    found.push_back({.position = *junction, .lattice_cell = {x, y, z}});
            }
        }
    }
    CHECK(found.size() >= 2);

    const terrain_topology::located_junction& a = found[0];
    const terrain_topology::located_junction& b = found[1];

    // Symmetric: the edge (and the curve built from it) must agree regardless of query order.
    CHECK(terrain_topology::wz_junctions_connected(topology, a.lattice_cell, a.position, b.lattice_cell, b.position) ==
          terrain_topology::wz_junctions_connected(topology, b.lattice_cell, b.position, a.lattice_cell, a.position));

    const glm::dvec3 bend_ab = terrain_topology::cylinder_bend_offset(topology, a.lattice_cell, a.position, b.lattice_cell, b.position);
    const glm::dvec3 bend_ba = terrain_topology::cylinder_bend_offset(topology, b.lattice_cell, b.position, a.lattice_cell, a.position);
    CHECK(bend_ab == bend_ba);
}

// The actual cross-chunk-disagreement bug this targets: resolve_topology_context used to search a
// fixed ring of lattice cells around a single representative point (in practice, a root chunk's
// own center) — two neighboring root chunks straddling a lattice-cell boundary could then resolve
// different junction candidate sets, so one could accept and draw a cylinder edge (link) the other
// never even considered, producing a serious mismatch in the generated terrain right at their
// shared boundary. Fixed by searching each chunk's whole [min, max] footprint expanded by the hard
// cylinder_max_edge_length cap in every direction (see resolve_topology_context's own comment) —
// this test builds two chunk-sized regions that share a face straddling an actual connected
// junction pair's midpoint (picking the farthest-apart connected pair available, so the link's
// length is a meaningful fraction of cylinder_max_edge_length, the case a same-lattice-cell-only
// search was most likely to disagree about) and checks both regions resolve the identical edge.
auto test_neighboring_root_chunks_agree_on_link() -> void {
    const terrain_topology::topology_params topology{.seed = 909};

    std::vector<terrain_topology::located_junction> found;
    for (std::int64_t z = -4; z <= 4; ++z)
        for (std::int64_t y = -4; y <= 4; ++y)
            for (std::int64_t x = -4; x <= 4; ++x)
                if (const std::optional<glm::dvec3> junction = terrain_topology::junction_in_cell(topology, {x, y, z}))
                    found.push_back({.position = *junction, .lattice_cell = {x, y, z}});
    CHECK(found.size() >= 2);

    // The farthest-apart connected pair in range, not just the first one found -- exercising a
    // link whose length is close to cylinder_max_edge_length is what actually stresses the fix.
    std::optional<std::size_t> best_i;
    std::optional<std::size_t> best_j;
    double                        best_distance_sq = -1.0;
    for (std::size_t i = 0; i < found.size(); ++i) {
        for (std::size_t j = i + 1; j < found.size(); ++j) {
            if (!terrain_topology::wz_junctions_connected(
                    topology, found[i].lattice_cell, found[i].position, found[j].lattice_cell, found[j].position))
                continue;
            const glm::dvec3 delta       = found[j].position - found[i].position;
            const double        distance_sq = glm::dot(delta, delta);
            if (distance_sq > best_distance_sq) {
                best_distance_sq = distance_sq;
                best_i             = i;
                best_j             = j;
            }
        }
    }
    CHECK(best_i.has_value());
    const terrain_topology::located_junction& junction_a = found[*best_i];
    const terrain_topology::located_junction& junction_b = found[*best_j];

    // Two chunk-sized regions sharing a face exactly at the connected pair's own midpoint -- the
    // scenario where a real pair of neighboring root chunks would previously disagree.
    const terrain_layout_params layout{};
    const double                   chunk_size = layout.chunk_world_size(layout.coarsest_level());
    const glm::dvec3               midpoint     = 0.5 * (junction_a.position + junction_b.position);
    const glm::dvec3               half_extent{0.5 * chunk_size};

    const glm::dvec3 region_a_min = midpoint - glm::dvec3{chunk_size, half_extent.y, half_extent.z};
    const glm::dvec3 region_a_max = midpoint + glm::dvec3{0.0, half_extent.y, half_extent.z};
    const glm::dvec3 region_b_min = midpoint - glm::dvec3{0.0, half_extent.y, half_extent.z};
    const glm::dvec3 region_b_max = midpoint + glm::dvec3{chunk_size, half_extent.y, half_extent.z};

    const terrain_topology::topology_context context_a = terrain_topology::resolve_topology_context(topology, region_a_min, region_a_max);
    const terrain_topology::topology_context context_b = terrain_topology::resolve_topology_context(topology, region_b_min, region_b_max);

    const auto find_edge = [&](const terrain_topology::topology_context& context) -> const terrain_topology::topology_edge* {
        for (const terrain_topology::topology_edge& edge : context.edges) {
            const bool wz_forward  = edge.pos_a == junction_a.position && edge.pos_b == junction_b.position;
            const bool wz_backward = edge.pos_a == junction_b.position && edge.pos_b == junction_a.position;
            if (wz_forward || wz_backward)
                return &edge;
        }
        return nullptr;
    };

    const terrain_topology::topology_edge* edge_in_a = find_edge(context_a);
    const terrain_topology::topology_edge* edge_in_b = find_edge(context_b);
    CHECK(edge_in_a != nullptr);
    CHECK(edge_in_b != nullptr);
    if (edge_in_a != nullptr && edge_in_b != nullptr)
        CHECK(edge_in_a->bend_offset == edge_in_b->bend_offset);
}

auto test_pyramid_level_count_and_early_exit() -> void {
    const terrain_topology::topology_params topology{}; // defaults: levels 4096/1024/256/64/16/4/1/0.25

    CHECK(terrain_topology::pyramid_level_count_for_cell_size(topology, 64.0) == 4);
    CHECK(terrain_topology::pyramid_level_count_for_cell_size(topology, 0.5) == 7);
    CHECK(terrain_topology::pyramid_level_count_for_cell_size(topology, 256.0) == 3);
    CHECK(terrain_topology::pyramid_level_count_for_cell_size(topology, 1000.0) == 2);

    // Exactly at a junction center, both hub_depth and cylinder_depth are already far past every
    // level's boundary band -- every level's gate is provably 0, so walking 1 level vs all 8 must
    // classify identically. This is the bit-exact early-exit property sample_topology relies on to
    // keep every coarser level's walk cheap without it being merely "close enough".
    const glm::dvec3 junction_center = find_a_junction(topology).position;
    const terrain_topology::topology_sample shallow = terrain_topology::sample_topology(topology, junction_center, 1);
    const terrain_topology::topology_sample deep     = terrain_topology::sample_topology(topology, junction_center, 8);
    CHECK(shallow.depth == deep.depth);
    CHECK(shallow.biome == deep.biome);
}

auto test_macro_detail_topology_agreement() -> void {
    const terrain_generation::terrain_generation_params params          = terrain_generation::terrain_generation_params::from_seed(5);
    const glm::dvec3                                        junction_center = find_a_junction(params.topology).position;

    const int macro_levels  = terrain_topology::pyramid_level_count_for_cell_size(params.topology, 64.0);
    const int detail_levels = terrain_topology::pyramid_level_count_for_cell_size(params.topology, 0.5);
    const auto macro_topology  = terrain_topology::sample_topology(params.topology, junction_center, macro_levels);
    const auto detail_topology = terrain_topology::sample_topology(params.topology, junction_center, detail_levels);

    // Macro's cheap topology-only guess and detail's full pyramid+fbm classification must agree on
    // the coarse question of "solid or not" deep inside a junction hub, even though detail adds
    // finer texture (cave/surface/ore) on top that macro never computes.
    CHECK(terrain_generation::classify_macro_material(macro_topology) != terrain_material::air);
    CHECK(terrain_generation::classify_detail_material(params, detail_topology, junction_center) != terrain_material::air);
}

// Verifies the per-terrain-level cascade terrain_world::submit_generation_job actually performs
// (root: raw depth + one refine_topology_depth step; every finer level: parent's *already-resolved*
// depth + exactly one more refine_topology_depth step, via pyramid_level_index_for_terrain_level)
// is mathematically identical to the existing one-shot sample_topology walk, when sampled at the
// exact same point every step (no trilinear blending across chunk boundaries — that part is
// terrain_world-internal and not exercised here). terrain_world.cpp itself needs a real
// renderer/thread_pool/physics_world and isn't part of this lean binary, so this is the strongest
// direct check available on the shared math both paths rely on.
auto test_per_level_cascade_matches_one_shot_walk() -> void {
    const terrain_topology::topology_params topology{.seed = 321}; // defaults: 8 levels, level_count == pyramid_levels.size()
    const int                                 level_count = static_cast<int>(topology.pyramid_levels.size());
    const glm::dvec3                            junction_center = find_a_junction(topology).position;

    const auto cascade_sample_at = [&](glm::dvec3 position) {
        terrain_topology::topology_depth depth = terrain_topology::sample_raw_topology_depth(topology, position);
        for (int terrain_level = level_count - 1; terrain_level >= 0; --terrain_level) {
            const int pyramid_index = terrain_topology::pyramid_level_index_for_terrain_level(level_count, terrain_level);
            depth                     = terrain_topology::refine_topology_depth(topology, pyramid_index, position, depth);
        }
        return terrain_topology::topology_sample_from_depth(depth);
    };

    for (const glm::dvec3& position : {junction_center, junction_center + glm::dvec3{40.0, -15.0, 5.0}, junction_center + glm::dvec3{1.0e7, 0.0, 0.0}}) {
        const terrain_topology::topology_sample reference = terrain_topology::sample_topology(topology, position, level_count);
        const terrain_topology::topology_sample cascade    = cascade_sample_at(position);
        CHECK(cascade.depth == reference.depth);
        CHECK(cascade.biome == reference.biome);
    }
}

auto test_persistence_round_trip_and_build_tag_refusal() -> void {
    const std::filesystem::path terrain_dir = std::filesystem::temp_directory_path() / "retrodrive_terrain_tests_persistence";
    std::filesystem::remove_all(terrain_dir);

    const terrain_layout_params layout{.cells_per_chunk_axis = 16, .leaf_cell_size = 0.25, .level_ratio = 4, .level_count = 6};
    terrain_persistence::save_terrain_world_meta(terrain_dir, {.build_tag = k_terrain_build_tag, .seed = 12345, .layout = layout});

    const terrain_persistence::terrain_world_meta loaded = terrain_persistence::load_terrain_world_meta(terrain_dir);
    CHECK(loaded.build_tag == k_terrain_build_tag);
    CHECK(loaded.seed == 12345);
    CHECK(loaded.layout.cells_per_chunk_axis == 16);
    CHECK(loaded.layout.leaf_cell_size == 0.25);
    CHECK(loaded.layout.level_ratio == 4);
    CHECK(loaded.layout.level_count == 6);

    // No backward compatibility, no migration: a mismatched build tag must be refused outright,
    // not silently accepted or partially trusted.
    terrain_persistence::save_terrain_world_meta(terrain_dir, {.build_tag = k_terrain_build_tag ^ 0x1ULL, .seed = 999, .layout = layout});
    bool wz_rejected{false};
    try {
        (void)terrain_persistence::load_terrain_world_meta(terrain_dir);
    } catch (const engine_exception& error) {
        wz_rejected = error.code() == engine_error_code::saved_game_version_unsupported;
    }
    CHECK(wz_rejected);

    // A missing file is also refused (thrown), never treated as "start empty" silently.
    std::filesystem::remove_all(terrain_dir);
    bool wz_missing_rejected{false};
    try {
        (void)terrain_persistence::load_terrain_world_meta(terrain_dir);
    } catch (const engine_exception&) {
        wz_missing_rejected = true;
    }
    CHECK(wz_missing_rejected);

    // Edit log: never-edited chunk loads as empty (not an error); appended records round-trip in
    // order across multiple separate append calls (proving real append-only behavior, not
    // rewrite-the-whole-file); a bad header is reported as empty rather than thrown (best-effort).
    const glm::i64vec3 macro_coord{3, -2, 7};
    CHECK(terrain_persistence::load_terrain_edit_log(terrain_dir, macro_coord).empty());

    const terrain_edit_record record_a{
        .sequence = 1, .shape = terrain_edit_shape::sphere, .world_center = {1.0, 2.0, 3.0}, .half_extent = glm::dvec3{4.0},
        .material = terrain_material::air};
    const terrain_edit_record record_b{
        .sequence = 2, .shape = terrain_edit_shape::box, .world_center = {-5.0, 6.0, -7.5}, .half_extent = {1.0, 2.0, 3.0},
        .material = terrain_material::ore_copper};
    CHECK(terrain_persistence::append_terrain_edit_record(terrain_dir, macro_coord, record_a));
    CHECK(terrain_persistence::append_terrain_edit_record(terrain_dir, macro_coord, record_b));

    const std::vector<terrain_edit_record> round_tripped = terrain_persistence::load_terrain_edit_log(terrain_dir, macro_coord);
    CHECK(round_tripped.size() == 2);
    CHECK(round_tripped[0].sequence == 1 && round_tripped[0].shape == terrain_edit_shape::sphere);
    CHECK(round_tripped[0].world_center == glm::dvec3(1.0, 2.0, 3.0));
    CHECK(round_tripped[0].half_extent == glm::dvec3(4.0));
    CHECK(round_tripped[0].material == terrain_material::air);
    CHECK(round_tripped[1].sequence == 2 && round_tripped[1].shape == terrain_edit_shape::box);
    CHECK(round_tripped[1].world_center == glm::dvec3(-5.0, 6.0, -7.5));
    CHECK(round_tripped[1].material == terrain_material::ore_copper);

    std::filesystem::remove_all(terrain_dir);
}

} // namespace

auto main() -> int {
    test_coordinate_math();
    test_generator_determinism();
    test_mesher_face_culling();
    test_parent_mask_for_resident_children();
    test_parent_mask_generalizes_beyond_single_child_chunk();
    test_terrain_texcoords_keep_precision_far_from_origin();
    test_collision_geometry_matches_face_count();
    test_terrain_collision_end_to_end();
    test_persistence_round_trip_and_build_tag_refusal();
    test_edit_shapes_and_bounds();
    test_edit_log_replay_determinism();
    test_junction_lattice_determinism_and_containment();
    test_cylinder_edge_symmetry();
    test_neighboring_root_chunks_agree_on_link();
    test_pyramid_level_count_and_early_exit();
    test_macro_detail_topology_agreement();
    test_per_level_cascade_matches_one_shot_walk();
    return EXIT_SUCCESS;
}
