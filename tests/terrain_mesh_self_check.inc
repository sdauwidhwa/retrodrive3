auto run_debug_self_check(uint64_t seed) -> void {
    using namespace terrain_system;
    log_info("terrain mesh self-check: starting (seed={})", seed);

    // Compare the accelerated weld against an independent ordered-map reference, including
    // negative coordinates, quantization ties, repeated positions, cancellation, and table growth.
    const auto check_weld = [](std::span<const glm::vec3> positions, std::span<const glm::vec3> normals, float cell_size) {
        welded_mesh_data                           expected;
        std::map<std::array<int64_t, 3>, uint32_t> reference;
        const double                               quantization = 1000000.0 / static_cast<double>(cell_size);
        for (size_t i = 0; i < positions.size(); ++i) {
            const auto                   position = positions[i];
            const std::array<int64_t, 3> key{
                std::llround(static_cast<double>(position.x) * quantization),
                std::llround(static_cast<double>(position.y) * quantization),
                std::llround(static_cast<double>(position.z) * quantization)};
            const auto [it, inserted] = reference.try_emplace(key, static_cast<uint32_t>(expected.positions.size()));
            if (inserted) {
                expected.positions.push_back(position);
                expected.normals.push_back(normals[i]);
            } else
                expected.normals[it->second] += normals[i];
            expected.indices.push_back(it->second);
        }
        for (auto& normal : expected.normals) {
            const auto length = glm::length(normal);
            normal            = length > 1e-8f ? normal / length : glm::vec3{0, 0, 1};
        }
        const auto actual = weld_vertices(positions, normals, cell_size);
        if (actual.positions != expected.positions || actual.normals != expected.normals || actual.indices != expected.indices)
            throw std::runtime_error("terrain vertex welding differs from reference");
    };
    check_weld({}, {}, 0.25f);
    std::vector<glm::vec3> weld_positions, weld_normals;
    for (int i = 0; i < 4096; ++i) {
        weld_positions.push_back({static_cast<float>(i - 2048), static_cast<float>(i % 17), static_cast<float>(i % 31)});
        weld_normals.push_back({1, 0, 0});
    }
    check_weld(weld_positions, weld_normals, 0.25f);
    for (int i = 0; i < 4096; ++i) {
        weld_positions.push_back(weld_positions[static_cast<size_t>(i)]);
        weld_normals.push_back({-1, 0, 0});
    }
    for (const float offset : {-1.0f, -0.5f, -0.25f, 0.0f, 0.25f, 0.5f, 1.0f}) {
        weld_positions.push_back({offset * 0.25e-6f, 0, 0});
        weld_normals.push_back({0, 1, 0});
    }
    check_weld(weld_positions, weld_normals, 0.25f);
    check_weld(weld_positions, weld_normals, 4096.0f);

    auto            payload = std::make_shared<chunk_surface_data>();
    constexpr float center  = static_cast<float>(k_chunk_size_in_cells) * 0.5f;
    constexpr float radius  = static_cast<float>(k_chunk_size_in_cells) * 0.3125f;
    for (int z = 0; z <= static_cast<int>(k_chunk_size_in_cells); ++z)
        for (int y = 0; y <= static_cast<int>(k_chunk_size_in_cells); ++y)
            for (int x = 0; x <= static_cast<int>(k_chunk_size_in_cells); ++x) {
                const float sdf = glm::length(glm::vec3{x - center, y - center, z - center}) - radius;
                payload->signed_distance.data[z][y][x] =
                    static_cast<int16_t>(std::lround(sdf * k_sdf_units_per_cell));
            }
    for (int z = 0; z < static_cast<int>(k_chunk_size_in_cells); ++z)
        for (int y = 0; y < static_cast<int>(k_chunk_size_in_cells); ++y)
            for (int x = 0; x < static_cast<int>(k_chunk_size_in_cells); ++x) {
                double fraction_sum = 0.0;
                for (int dz = 0; dz < 2; ++dz)
                    for (int dy = 0; dy < 2; ++dy)
                        for (int dx = 0; dx < 2; ++dx)
                            fraction_sum += payload->signed_distance.data[z + dz][y + dy][x + dx] <= 0 ? 1.0 : 0.0;
                payload->density.data[z][y][x] = static_cast<uint8_t>(std::lround(fraction_sum / 8.0 * 255.0));
            }
    chunk sphere{.m_content = chunk_content::surface, .m_surface = std::move(payload)};

    const cpu_mesh       cubic_sphere_mesh = build_terrain_mesh({.self = sphere}, 0, terrain_mesh_algorithm::cubic);
    const manifold_stats cubic_stats       = compute_manifold_stats(cubic_sphere_mesh);
    log_info("terrain mesh self-check: cubic sphere -> {} triangles, {} non-manifold edges (expect >0, 0)",
             cubic_stats.triangles,
             cubic_stats.non_manifold_edges);

    const auto check_indexed = [](const terrain_mesh_input& input, int lod) {
        const auto indexed          = build_smooth_terrain_mesh(input, lod);
        const auto reference        = build_smooth_terrain_mesh(input, lod, true);
        const auto actual_indices   = indexed.indices().indices();
        const auto expected_indices = reference.indices().indices();
        if (actual_indices.size() != expected_indices.size())
            throw std::runtime_error("indexed terrain changed triangle count");
        const float tolerance = static_cast<float>(cell_size_in_meters(lod)) * 8e-6f;
        for (size_t i = 0; i < actual_indices.size(); ++i) {
            const auto actual   = indexed.vertices().positions()[actual_indices[i]];
            const auto expected = reference.vertices().positions()[expected_indices[i]];
            if (glm::length(actual - expected) > tolerance)
                throw std::runtime_error("indexed terrain changed surface geometry");
        }
        for (const auto normal : indexed.vertices().normals())
            if (!std::isfinite(normal.x) || !std::isfinite(normal.y) || !std::isfinite(normal.z) || std::abs(glm::length(normal) - 1) > 1e-4f)
                throw std::runtime_error("indexed terrain produced an invalid normal");
    };
    check_indexed({.self = sphere}, 0);
    auto plane = std::make_shared<chunk_surface_data>();
    for (size_t z = 0; z < k_chunk_size_in_vertices; ++z)
        for (size_t y = 0; y < k_chunk_size_in_vertices; ++y)
            for (size_t x = 0; x < k_chunk_size_in_vertices; ++x)
                plane->signed_distance.data[z][y][x] = static_cast<int16_t>((static_cast<int>(x) - static_cast<int>(k_chunk_size_in_cells / 2)) * 256);
    check_indexed({
                      .self = {.m_content = chunk_content::surface, .m_surface = plane}
    },
                  0);
    check_indexed({
                      .self = {.m_content = chunk_content::surface, .m_surface = plane}
    },
                  14);

    const cpu_mesh       smooth_sphere_mesh = build_terrain_mesh({.self = sphere}, 0, terrain_mesh_algorithm::smooth);
    const manifold_stats smooth_stats       = compute_manifold_stats(smooth_sphere_mesh);
    log_info("terrain mesh self-check: smooth sphere -> {} triangles, {} non-manifold edges (expect >0, 0)",
             smooth_stats.triangles,
             smooth_stats.non_manifold_edges);

    // A single solid cell in an otherwise-empty chunk must produce exactly one exposed cube: 6
    // faces, 12 triangles, entirely closed (0 non-manifold edges) -- the minimal case that would
    // catch a face-winding, face-culling, or index-buffer mistake in the cube mesher itself.
    auto single_cell_payload = std::make_shared<chunk_surface_data>();
    for (int z = 0; z <= static_cast<int>(k_chunk_size_in_cells); ++z)
        for (int y = 0; y <= static_cast<int>(k_chunk_size_in_cells); ++y)
            for (int x = 0; x <= static_cast<int>(k_chunk_size_in_cells); ++x)
                single_cell_payload->signed_distance.data[z][y][x] = 4096; // far outside (empty)
    for (int dz = 0; dz < 2; ++dz)
        for (int dy = 0; dy < 2; ++dy)
            for (int dx = 0; dx < 2; ++dx)
                single_cell_payload->signed_distance.data[10 + dz][10 + dy][10 + dx] = -4096; // inside (solid)
    single_cell_payload->density.data[10][10][10] = 255;
    chunk                single_cell{.m_content = chunk_content::surface, .m_surface = std::move(single_cell_payload)};
    const cpu_mesh       single_cell_mesh  = build_terrain_mesh({.self = single_cell}, 0, terrain_mesh_algorithm::cubic);
    const manifold_stats single_cell_stats = compute_manifold_stats(single_cell_mesh);
    log_info("terrain mesh self-check: single solid cell -> {} triangles, {} non-manifold edges "
             "(expect 12, 0)",
             single_cell_stats.triangles,
             single_cell_stats.non_manifold_edges);

    // A LOD0 chunk immediately to the right of a LOD1 chunk must inherit the LOD1 field on its
    // negative-X face. This directly verifies the coordinate mapping used to close mixed-LOD
    // boundaries, including a non-axis-aligned contour on that face.
    const chunk_id coarse_id{.lod = 1, .z = 0, .y = 0, .x = 0};
    const chunk_id fine_id{.lod = 0, .z = 0, .y = 0, .x = 2};
    auto           coarse_payload = std::make_shared<chunk_surface_data>();
    auto           fine_payload   = std::make_shared<chunk_surface_data>();
    const double   coarse_cell    = cell_size_in_meters(coarse_id.lod);
    for (int z = 0; z <= static_cast<int>(k_chunk_size_in_cells); ++z) {
        for (int y = 0; y <= static_cast<int>(k_chunk_size_in_cells); ++y) {
            for (int x = 0; x <= static_cast<int>(k_chunk_size_in_cells); ++x) {
                // Include a component normal to the shared face. A correct transition preserves
                // this tilted plane throughout the blend band; copying only the face value inward
                // would incorrectly flatten that component into a shelf.
                const double sdf                              = (x * coarse_cell - chunk_span_in_meters(coarse_id.lod)) * 0.5 +
                                                                y * coarse_cell + z * coarse_cell * 0.375 - 6.0;
                coarse_payload->signed_distance.data[z][y][x] = static_cast<int16_t>(
                    std::lround(sdf / coarse_cell * k_sdf_units_per_cell));
                const double fine_cell                      = cell_size_in_meters(fine_id.lod);
                const double fine_sdf                       = x * fine_cell * 0.5 + y * fine_cell +
                                                              z * fine_cell * 0.375 - 6.0;
                fine_payload->signed_distance.data[z][y][x] = static_cast<int16_t>(
                    std::lround(fine_sdf / fine_cell * k_sdf_units_per_cell));
            }
        }
    }
    chunk                          coarse{.m_content = chunk_content::surface, .m_surface = coarse_payload};
    chunk                          fine{.m_content = chunk_content::surface, .m_surface = fine_payload};
    const smooth_boundary_neighbor face_source{
        .id                = coarse_id,
        .snapshot          = coarse,
        .contact_direction = {-1, 0, 0}
    };
    terrain_mesh_input transition_input{.self_id = fine_id, .self = fine};
    transition_input.boundary_neighbors.push_back(face_source);
    double max_face_error = 0.0;
    for (int z = 0; z <= static_cast<int>(k_chunk_size_in_cells); ++z) {
        for (int y = 0; y <= static_cast<int>(k_chunk_size_in_cells); ++y) {
            const glm::dvec3 point    = chunk_origin_in_meters(fine_id) +
                                        glm::dvec3{0.0,
                                                   y * cell_size_in_meters(fine_id.lod),
                                                   z * cell_size_in_meters(fine_id.lod)};
            const float      expected = sample_coarse_face(face_source, point, 0);
            const float      actual   = sample_smooth_sdf(transition_input, fine_id.lod, z, y, 0);
            max_face_error            = std::max(max_face_error,
                                                 std::abs(static_cast<double>(expected - actual)));
        }
    }
    log_info("terrain mesh self-check: mixed-LOD shared-face scalar max error = {:.6f}m (expect 0)",
             max_face_error);

    double max_transition_band_error = 0.0;
    for (int x = 0; x <= 4; ++x) {
        for (int z = 0; z <= static_cast<int>(k_chunk_size_in_cells); ++z) {
            for (int y = 0; y <= static_cast<int>(k_chunk_size_in_cells); ++y) {
                const float expected      = fine.signed_distance_at(z, y, x, fine_id.lod);
                const float actual        = sample_smooth_sdf(transition_input, fine_id.lod, z, y, x);
                max_transition_band_error = std::max(
                    max_transition_band_error,
                    std::abs(static_cast<double>(expected - actual)));
            }
        }
    }
    log_info("terrain mesh self-check: affine mixed-LOD transition-band max error = {:.6f}m (expect 0)",
             max_transition_band_error);

    // A non-affine coarse cube distinguishes the actual face tetrahedron derivative from the old
    // parallel-slice estimate. Make the fine field deliberately unrelated as well: the first fine
    // layer must still be the exact continuation of the coarse tetrahedron, because blending there
    // would change the piecewise-linear surface derivative at the seam.
    auto derivative_coarse_payload = std::make_shared<chunk_surface_data>();
    auto derivative_fine_payload   = std::make_shared<chunk_surface_data>();
    for (int z = 0; z <= static_cast<int>(k_chunk_size_in_cells); ++z) {
        for (int y = 0; y <= static_cast<int>(k_chunk_size_in_cells); ++y) {
            for (int x = 0; x <= static_cast<int>(k_chunk_size_in_cells); ++x) {
                derivative_coarse_payload->signed_distance.data[z][y][x] = static_cast<int16_t>(
                    -12000 + 53 * x + 7 * y * y + 5 * z * z + 3 * y * z);
                derivative_fine_payload->signed_distance.data[z][y][x] = static_cast<int16_t>(
                    8000 - 11 * x + 17 * y - 19 * z);
            }
        }
    }
    const chunk derivative_coarse{
        .m_content = chunk_content::surface,
        .m_surface = derivative_coarse_payload,
    };
    const chunk derivative_fine{
        .m_content = chunk_content::surface,
        .m_surface = derivative_fine_payload,
    };
    const smooth_boundary_neighbor derivative_source{
        .id                = coarse_id,
        .snapshot          = derivative_coarse,
        .contact_direction = {-1, 0, 0},
    };
    terrain_mesh_input derivative_input{.self_id = fine_id, .self = derivative_fine};
    derivative_input.boundary_neighbors.push_back(derivative_source);
    double       max_derivative_error = 0.0;
    const double fine_cell            = cell_size_in_meters(fine_id.lod);
    for (int z = 1; z < static_cast<int>(k_chunk_size_in_cells); z += 2) {
        for (int y = 1; y < static_cast<int>(k_chunk_size_in_cells); y += 2) {
            const glm::dvec3 boundary_point = chunk_origin_in_meters(fine_id) +
                                              glm::dvec3{0.0, y * fine_cell, z * fine_cell};
            const glm::dvec3 coarse_lattice =
                (boundary_point - chunk_origin_in_meters(coarse_id)) / coarse_cell;
            const int   coarse_y  = static_cast<int>(std::floor(coarse_lattice.y));
            const int   coarse_z  = static_cast<int>(std::floor(coarse_lattice.z));
            const float projected = derivative_coarse.signed_distance_at(
                coarse_z,
                coarse_y,
                static_cast<int>(k_chunk_size_in_cells),
                coarse_id.lod);
            const float inward = derivative_coarse.signed_distance_at(
                coarse_z,
                coarse_y,
                static_cast<int>(k_chunk_size_in_cells) - 1,
                coarse_id.lod);
            const float expected_delta  = (projected - inward) * static_cast<float>(fine_cell / coarse_cell);
            const float actual_boundary = sample_smooth_sdf(derivative_input, fine_id.lod, z, y, 0);
            const float actual_first    = sample_smooth_sdf(derivative_input, fine_id.lod, z, y, 1);
            max_derivative_error        = std::max(
                max_derivative_error,
                std::abs(static_cast<double>((actual_first - actual_boundary) - expected_delta)));
        }
    }
    log_info("terrain mesh self-check: non-affine mixed-LOD first-cell derivative max error = {:.6f}m "
             "(expect 0)",
             max_derivative_error);

    // At the fine chunk's negative-X/negative-Y edge, a LOD2 neighbor must win over the LOD1 face
    // neighbor. This is a genuine two-axis edge contact (contact_axes==2, routed through
    // sample_coarse_edge_or_corner), not a second face.
    const chunk_id edge_coarse_id{.lod = 2, .z = 0, .y = -4, .x = 0};
    auto           edge_coarse_payload = std::make_shared<chunk_surface_data>();
    const double   edge_coarse_cell    = cell_size_in_meters(edge_coarse_id.lod);
    for (int z = 0; z <= static_cast<int>(k_chunk_size_in_cells); ++z)
        for (int y = 0; y <= static_cast<int>(k_chunk_size_in_cells); ++y)
            for (int x = 0; x <= static_cast<int>(k_chunk_size_in_cells); ++x) {
                const double sdf                                   = x * edge_coarse_cell + z * edge_coarse_cell * 0.625 - 20.0;
                edge_coarse_payload->signed_distance.data[z][y][x] = static_cast<int16_t>(
                    std::lround(sdf / edge_coarse_cell * k_sdf_units_per_cell));
            }
    chunk                          edge_coarse{.m_content = chunk_content::surface, .m_surface = edge_coarse_payload};
    const smooth_boundary_neighbor edge_source{
        .id                = edge_coarse_id,
        .snapshot          = edge_coarse,
        .contact_direction = {-1, -1, 0}
    };
    transition_input.boundary_neighbors.push_back(edge_source);
    double max_edge_error = 0.0;
    for (int z = 0; z <= static_cast<int>(k_chunk_size_in_cells); ++z) {
        const glm::dvec3 point    = chunk_origin_in_meters(fine_id) +
                                    glm::dvec3{0.0, 0.0, z * cell_size_in_meters(fine_id.lod)};
        const float      expected = sample_coarse_edge_or_corner(edge_source, point);
        const float      actual   = sample_smooth_sdf(transition_input, fine_id.lod, z, 0, 0);
        max_edge_error            = std::max(max_edge_error, std::abs(static_cast<double>(expected - actual)));
    }
    log_info("terrain mesh self-check: mixed-LOD canonical edge scalar max error = {:.6f}m (expect 0)",
             max_edge_error);

    // A genuine three-axis corner: a LOD3 neighbor must win over both the LOD2 edge and the LOD1
    // face at the single shared corner vertex, exercising contact_axes==3 end to end.
    const chunk_id corner_coarse_id{.lod = 3, .z = 0, .y = -8, .x = -8};
    auto           corner_coarse_payload = std::make_shared<chunk_surface_data>();
    const double   corner_coarse_cell    = cell_size_in_meters(corner_coarse_id.lod);
    for (int z = 0; z <= static_cast<int>(k_chunk_size_in_cells); ++z)
        for (int y = 0; y <= static_cast<int>(k_chunk_size_in_cells); ++y)
            for (int x = 0; x <= static_cast<int>(k_chunk_size_in_cells); ++x) {
                const double sdf                                     = x * corner_coarse_cell * 0.4 + y * corner_coarse_cell * 0.3 -
                                                                       z * corner_coarse_cell * 0.5 - 15.0;
                corner_coarse_payload->signed_distance.data[z][y][x] = static_cast<int16_t>(
                    std::lround(sdf / corner_coarse_cell * k_sdf_units_per_cell));
            }
    chunk                          corner_coarse{.m_content = chunk_content::surface, .m_surface = corner_coarse_payload};
    const smooth_boundary_neighbor corner_source{
        .id                = corner_coarse_id,
        .snapshot          = corner_coarse,
        .contact_direction = {-1, -1, -1}
    };
    transition_input.boundary_neighbors.push_back(corner_source);
    const glm::dvec3 corner_point    = chunk_origin_in_meters(fine_id);
    const float      corner_expected = sample_coarse_edge_or_corner(corner_source, corner_point);
    const float      corner_actual   = sample_smooth_sdf(transition_input, fine_id.lod, 0, 0, 0);
    log_info("terrain mesh self-check: mixed-LOD canonical corner scalar error = {:.6f}m (expect 0)",
             std::abs(static_cast<double>(corner_expected - corner_actual)));

    check_indexed(transition_input, fine_id.lod);
    const cpu_mesh transition_mesh        = build_terrain_mesh(transition_input, fine_id.lod, terrain_mesh_algorithm::smooth);
    size_t         vertices_outside_owner = 0;
    const float    fine_span              = static_cast<float>(chunk_span_in_meters(fine_id.lod));
    for (glm::vec3 position : transition_mesh.vertices().positions()) {
        if (position.x < 0.0f || position.y < 0.0f || position.z < 0.0f ||
            position.x > fine_span || position.y > fine_span || position.z > fine_span)
            ++vertices_outside_owner;
    }
    log_info("terrain mesh self-check: mixed-LOD vertices outside owning chunk = {} (expect 0)",
             vertices_outside_owner);
    if (smooth_stats.triangles == 0 || smooth_stats.non_manifold_edges || cubic_stats.triangles == 0 || cubic_stats.non_manifold_edges || single_cell_stats.triangles != 12 || single_cell_stats.non_manifold_edges || vertices_outside_owner)
        throw std::runtime_error("terrain mesh topology self-check failed");
    log_info("terrain mesh self-check: indexed geometry, normals, and topology passed");
}
