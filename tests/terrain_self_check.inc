auto run_debug_self_check(uint64_t seed) -> void {
    for (const glm::dvec3 position : {
             glm::dvec3{0},
             glm::dvec3{-1},
             glm::dvec3{-262144, 262144, -524288}
    }) {
        const auto       roots            = interest_roots(position);
        const double     reference_span   = k_lod_reference_chunk_cells * cell_size_in_meters(15);
        const glm::dvec3 reference_origin = glm::floor(position / reference_span) * reference_span;
        constexpr int    margin           = k_poi_lod_split_chunks + 1;
        const auto       expected_min     = reference_origin - glm::dvec3{margin * reference_span};
        const auto       expected_max     = reference_origin + glm::dvec3{(margin + 1) * reference_span};
        const auto       actual_min       = chunk_origin_in_meters(roots.front());
        const auto       actual_max       = chunk_origin_in_meters(roots.back()) + glm::dvec3{chunk_span_in_meters(15)};
        if (actual_min != expected_min || actual_max != expected_max || lod_split_distance_in_meters(0) != 8.0)
            throw std::runtime_error("chunk-size experiment changed physical interest coverage");
    }

    log_info("terrain self-check: starting (seed={})", seed);
    world sample_world(seed);

    {
        deterministic_generation_cache<uint64_t, uint64_t> cache;
        const bool                                         missing_not_ready = !cache.try_get(7);
        std::atomic<uint32_t>                              generation_calls{0};
        std::atomic<uint32_t>                              waiters_started{0};
        std::atomic<bool>                                  producer_ready{false};
        std::atomic<bool>                                  release_producer{false};
        std::array<uint64_t, 8>                            results{};
        std::vector<std::jthread>                          callers;
        callers.emplace_back([&] {
            results[0] = *cache.get_or_generate(7, [&] {
                ++generation_calls;
                producer_ready = true;
                while (!release_producer.load())
                    std::this_thread::yield();
                return uint64_t{42};
            });
        });
        while (!producer_ready.load())
            std::this_thread::yield();
        const bool in_progress_not_ready = !cache.try_get(7);
        for (size_t i = 1; i < results.size(); ++i) {
            callers.emplace_back([&, i] {
                ++waiters_started;
                results[i] = *cache.get_or_generate(7, [&] {
                    ++generation_calls;
                    return uint64_t{99};
                });
            });
        }
        while (waiters_started.load() != results.size() - 1)
            std::this_thread::yield();
        release_producer = true;
        callers.clear(); // jthread destruction joins before inspecting results
        const auto ready             = cache.try_get(7);
        const bool shared_one_result = missing_not_ready && in_progress_not_ready && ready && *ready == 42 &&
                                       generation_calls.load() == 1 &&
                                       std::ranges::all_of(results, [](uint64_t value) { return value == 42; });
        log_info("terrain self-check: deterministic non-blocking readiness and single-flight result={} (expect true)",
                 shared_one_result);
    }

    {
        const std::array<chunk_id, 4> ids{
            {{0, -1, 2, -3}, {9, -512, 1024, -1536}, {13, -8192, 16384, -24576}, {14, -16384, 32768, -49152}}
        };
        bool   exact     = true;
        double max_error = 0.0;
        for (chunk_id id : ids) {
            const generated_terrain_noise generated = generate_terrain_noise(seed, id);
            const glm::dvec3              origin    = chunk_origin_in_meters(id);
            const double                  cell      = cell_size_in_meters(id.lod);
            for (size_t z = 0; z < k_chunk_size_in_vertices; ++z) {
                for (size_t y = 0; y < k_chunk_size_in_vertices; ++y) {
                    for (size_t x = 0; x < k_chunk_size_in_vertices; ++x) {
                        const glm::dvec3 position = origin + glm::dvec3(static_cast<double>(x) * cell,
                                                                        static_cast<double>(y) * cell,
                                                                        static_cast<double>(z) * cell);
                        double           expected = 0.0;
                        for (const terrain_noise_layer& layer : k_terrain_noise_layers) {
                            const double amplitude  = layer.amplitude_meters *
                                                      terrain_noise_layer_weight(id.lod, layer.lod);
                            expected               += amplitude * terrain_layer_noise(seed, position, layer);
                        }
                        const double actual  = apply_generated_terrain_noise(0.0, generated, z, y, x);
                        exact               &= actual == expected;
                        max_error            = std::max(max_error, std::abs(actual - expected));
                    }
                }
            }
        }
        log_info("terrain self-check: cached checkpoint/intermediate noise matches complete scalar lattices exactly={}, max error={:.9f} (expect true, 0)",
                 exact,
                 max_error);
    }

    {
        const chunk_id                                 root{15, 0, 0, 0};
        const std::shared_ptr<const web_gather_result> web           = gather_web_for_root(seed, root);
        double                                         max_bvh_error = 0.0;
        for (int sample = 0; sample < 256; ++sample) {
            const uint64_t   bits = hash_mix(seed + static_cast<uint64_t>(sample));
            const glm::dvec3 unit{static_cast<double>((bits >> 0) & 0xffff) / 65535.0,
                                  static_cast<double>((bits >> 16) & 0xffff) / 65535.0,
                                  static_cast<double>((bits >> 32) & 0xffff) / 65535.0};
            const glm::dvec3 point       = chunk_origin_in_meters(root) + unit * chunk_span_in_meters(root.lod);
            const double     brute       = distance_to_web(point, web->junctions, web->links);
            const double     accelerated = accelerated_distance_to_web(point, *web);
            max_bvh_error                = std::max(max_bvh_error, std::abs(brute - accelerated));
        }
        log_info("terrain self-check: topology BVH max error across 256 probes = {:.6f}m (expect 0)",
                 max_bvh_error);

        const chunk_id                                 left_root{15, 0, 0, -(int64_t{1} << 15)};
        const std::shared_ptr<const web_gather_result> left_web              = gather_web_for_root(seed, left_root);
        double                                         max_root_border_error = 0.0;
        for (int z = 0; z <= static_cast<int>(k_chunk_size_in_cells); ++z) {
            for (int y = 0; y <= static_cast<int>(k_chunk_size_in_cells); ++y) {
                const glm::dvec3 point{0.0,
                                       static_cast<double>(y) * cell_size_in_meters(15),
                                       static_cast<double>(z) * cell_size_in_meters(15)};
                const double     from_left  = accelerated_distance_to_web(point, *left_web);
                const double     from_right = accelerated_distance_to_web(point, *web);
                max_root_border_error       = std::max(max_root_border_error, std::abs(from_left - from_right));
            }
        }
        log_info("terrain self-check: adjacent-root shared-border max error = {:.6f}m (expect 0)",
                 max_root_border_error);
    }

    // Direct LOD generation must not materialize either descendants or ancestors.
    const chunk lod9        = sample_world.get_or_create_chunk({9, 0, 0, 0});
    const bool  lod8_absent = !sample_world.try_get_chunk({8, 0, 0, 0}).has_value();
    const bool  lod0_absent = !sample_world.try_get_chunk({0, 0, 0, 0}).has_value();
    log_info("terrain self-check: direct LOD9 content={}, LOD8 absent={}, LOD0 absent={} (expect true, true)",
             static_cast<int>(lod9.m_content),
             lod8_absent,
             lod0_absent);

    const lod15_meta_list_junction nearby =
        generate_junctions_near(seed, glm::dvec3{-200000.0}, glm::dvec3{200000.0});
    if (!nearby.junction_centers.empty()) {
        const glm::dvec3   center         = nearby.junction_centers.front();
        const glm::dvec3   surface_point  = center + glm::dvec3{k_junction_radius, 0.0, 0.0};
        const double       lod15_sdf      = sample_world.sample_signed_distance(surface_point, 15);
        const double       lod12_sdf      = sample_world.sample_signed_distance(surface_point, 12);
        const double       lod9_sdf       = sample_world.sample_signed_distance(surface_point, 9);
        const chunk_lookup surface_lookup = locate(surface_point, 12);
        const chunk        surface_chunk  = sample_world.get_or_create_chunk(surface_lookup.id);
        log_info("terrain self-check: cascade at a base surface -- LOD15={:.1f}, LOD12={:.1f}, "
                 "LOD9={:.1f}m; direct LOD12 content={} (checkpoint amplitudes {:.0f}m then {:.0f}m)",
                 lod15_sdf,
                 lod12_sdf,
                 lod9_sdf,
                 static_cast<int>(surface_chunk.m_content),
                 k_terrain_noise_layers[0].amplitude_meters,
                 k_terrain_noise_layers[1].amplitude_meters);

        const double                    before                 = sample_world.sample_signed_distance(center);
        const chunk_id                  edited_chunk_id        = locate(center, 3).id;
        const chunk                     cached_before_edit     = sample_world.get_or_create_chunk(edited_chunk_id);
        const terrain_extraction_result extraction             = sample_world.extract_sphere(center, 5000.0, 8);
        const terrain_edit_id           edit                   = extraction.edit_id;
        const bool                      cache_stale_after_edit = !sample_world.chunk_is_current(edited_chunk_id);
        const chunk                     rebuilt_after_edit     = sample_world.get_or_create_chunk(edited_chunk_id);
        const double                    after                  = sample_world.sample_signed_distance(center);
        sample_world.remove_terrain_edit(edit);
        const bool   cache_stale_after_remove = !sample_world.chunk_is_current(edited_chunk_id);
        const chunk  rebuilt_after_remove     = sample_world.get_or_create_chunk(edited_chunk_id);
        const double restored                 = sample_world.sample_signed_distance(center);
        log_info("terrain self-check: terraform CSG at junction center {:.1f} -> {:.1f} -> {:.1f}m "
                 "(expect negative, positive, restored); cache stale edit/remove={}, {}, "
                 "versions {} -> {} -> {}",
                 before,
                 after,
                 restored,
                 cache_stale_after_edit,
                 cache_stale_after_remove,
                 cached_before_edit.m_version,
                 rebuilt_after_edit.m_version,
                 rebuilt_after_remove.m_version);
        log_info("terrain self-check: extraction estimated {:.1f}m^3 with {:.1f}m spacing (expect >0)",
                 extraction.estimated_removed_volume_m3,
                 extraction.sample_spacing_meters);
    }

    {
        world_partition   partition;
        thread_pool       workers{4, 0, 15};
        const interest_id interest = partition.register_interest();
        partition.set_poi(interest, 1, glm::dvec3{0.0});
        const auto&            view            = *partition.find_interest(interest);
        const auto             attention_start = std::chrono::steady_clock::now();
        const auto             deadline        = attention_start + std::chrono::seconds(30);
        std::optional<int64_t> first_lod0_ms;
        do {
            partition.update(sample_world, workers);
            if (!first_lod0_ms && std::ranges::any_of(view.data_ready_chunks(), [](const auto& entry) {
                    return entry.first.lod == 0;
                })) {
                first_lod0_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                    std::chrono::steady_clock::now() - attention_start)
                                    .count();
            }
            if (!view.desired_chunks().empty() &&
                view.data_ready_chunks().size() == view.desired_chunks().size() &&
                std::ranges::all_of(partition.requested_chunks(), [&](const auto& entry) {
                    return sample_world.chunk_is_current(entry.first);
                }))
                break;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        } while (std::chrono::steady_clock::now() < deadline);
        log_info("terrain self-check: attention has {} eventual leaves and {} chunks in its "
                 "current non-overlapping ready cover",
                 view.desired_chunks().size(),
                 view.data_ready_chunks().size());
        const size_t desired_lod0 = static_cast<size_t>(std::ranges::count_if(
            view.desired_chunks(),
            [](const auto& entry) { return entry.first.lod == 0; }));
        const size_t ready_lod0   = static_cast<size_t>(std::ranges::count_if(
            view.data_ready_chunks(),
            [](const auto& entry) { return entry.first.lod == 0; }));
        log_info("terrain self-check: LOD0 leaves desired={}, ready={} (expect equal and >0)",
                 desired_lod0,
                 ready_lod0);
        log_info("terrain self-check: first ready LOD0 cover appeared after {}ms",
                 first_lod0_ms.value_or(-1));
        if (ready_lod0 == 0 || ready_lod0 != desired_lod0 ||
            !std::ranges::all_of(partition.requested_chunks(), [&](const auto& entry) {
                return sample_world.chunk_is_current(entry.first);
            }))
            throw std::runtime_error("stationary terrain generation did not finish before the deadline");
        size_t surface_chunks = 0;
        for (const auto& [id, distance] : partition.requested_chunks()) {
            const auto value  = sample_world.try_get_chunk(id);
            surface_chunks   += value && value->m_surface != nullptr;
        }
        fmt::print("Terrain {} cells: {} requested, {} leaves, {} surface payloads, {} payload bytes, first LOD0 {} ms\n",
                   k_chunk_size_in_cells,
                   partition.requested_chunks().size(),
                   view.desired_chunks().size(),
                   surface_chunks,
                   surface_chunks * sizeof(chunk_surface_data),
                   first_lod0_ms.value_or(-1));
        partition.update(sample_world, workers);
        const uint64_t settled_selection = view.selection_revision();
        const auto     settled_start     = std::chrono::steady_clock::now();
        constexpr int  settled_updates   = 10000;
        for (int iteration = 0; iteration < settled_updates; ++iteration) {
            partition.set_poi(interest, 1, glm::dvec3{0.0});
            partition.update(sample_world, workers);
        }
        if (view.selection_revision() != settled_selection)
            throw std::runtime_error("stationary terrain interest rebuilt its selection");
        const auto settled_us = std::chrono::duration<double, std::micro>(
                                    std::chrono::steady_clock::now() - settled_start)
                                    .count();
        log_info("terrain self-check: settled attention update averages {:.4f}ms",
                 static_cast<double>(settled_us) / 1000.0 / settled_updates);

        partition.set_poi(interest, 2, glm::dvec3{4.0, 0.0, 0.0});
        partition.update(sample_world, workers);
        std::vector<chunk_id> combined_leaves;
        combined_leaves.reserve(view.desired_chunks().size());
        for (const auto& [id, distance] : view.desired_chunks())
            combined_leaves.push_back(id);
        // Octree-aligned overlap and neighbor checks stay linear in leaf count. An all-pairs
        // check would make a matched-coverage 16-cell experiment quadratic in its larger cover.
        const auto inspect_cover = [](std::span<const chunk_id> cover) {
            const chunk_id_set ids(cover.begin(), cover.end());
            size_t             overlaps   = 0;
            int                difference = 0;
            for (const auto id : cover) {
                auto ancestor = id;
                while (ancestor.lod < 15) {
                    ancestor  = ancestor.get_parent();
                    overlaps += ids.contains(ancestor);
                }
                const int64_t span = int64_t{1} << id.lod;
                for (int z = -1; z <= 1; ++z)
                    for (int y = -1; y <= 1; ++y)
                        for (int x = -1; x <= 1; ++x) {
                            if (!(x || y || z))
                                continue;
                            const auto offset = [&](int direction) { return direction < 0 ? int64_t{-1} : direction > 0 ? span
                                                                                                                        : span / 2; };
                            chunk_id   probe{.lod = 0, .z = id.z + offset(z), .y = id.y + offset(y), .x = id.x + offset(x)};
                            while (probe.lod < 15) {
                                probe = probe.get_parent();
                                if (probe.lod > id.lod && ids.contains(probe))
                                    difference = std::max(difference, probe.lod - id.lod);
                            }
                        }
            }
            return std::pair{overlaps, difference};
        };
        const std::array overlap_fixture{
            chunk_id{1, 0, 0, 0},
            chunk_id{0, 0, 0, 0}
        };
        const std::array seam_fixture{
            chunk_id{2, 0, 0, 0},
            chunk_id{0, 0, 0, 4}
        };
        if (inspect_cover(overlap_fixture).first != 1 || inspect_cover(seam_fixture).second != 2)
            throw std::runtime_error("terrain cover validation fixture failed");
        const auto [overlaps, max_touching_lod_difference] = inspect_cover(combined_leaves);
        log_info("terrain self-check: combined two-POI octree has {} overlapping leaf pairs (expect 0)",
                 overlaps);
        log_info("terrain self-check: cubic LOD cover max face/edge/corner difference={} (expect <=1)",
                 max_touching_lod_difference);

        // desired_chunks() is a single top-down recursion and is non-overlapping by construction,
        // so it can never catch a real overlap bug. data_ready_chunks() is select_ready_cover's actual
        // partial-readiness fallback/rollback output -- the cover terrain_render_manager consumes
        // -- so it is the one that actually needs checking here.
        std::vector<chunk_id> combined_render;
        combined_render.reserve(view.data_ready_chunks().size());
        for (const auto& [id, distance] : view.data_ready_chunks())
            combined_render.push_back(id);
        const auto render_overlaps = inspect_cover(combined_render).first;
        log_info("terrain self-check: combined two-POI ready cover has {} overlapping leaf pairs (expect 0)",
                 render_overlaps);
        if (overlaps != 0 || render_overlaps != 0 || max_touching_lod_difference > 1)
            throw std::runtime_error("terrain interest cover overlap or LOD balance regression");

        const interest_id other_interest = partition.register_interest();
        partition.set_poi(other_interest, 1, glm::dvec3{0.0});
        partition.update(sample_world, workers);
        const auto& other_view = *partition.find_interest(other_interest);
        if (other_view.data_ready_chunks().empty())
            throw std::runtime_error("new terrain interest could not reuse generated data");
        const uint64_t selection_before_edit       = view.selection_revision();
        const uint64_t other_selection_before_edit = other_view.selection_revision();
        const chunk_id edited_chunk                = locate(glm::dvec3{1.0}, 0).id;
        const auto     old_snapshot                = *sample_world.try_get_chunk(edited_chunk);
        const uint64_t old_data_revision           = sample_world.data_revision();
        const auto     edit                        = sample_world.terraform_sphere(glm::dvec3{1.0}, 0.5, terraform_operation::add_solid);
        const auto     wait_for_current            = [&] {
            const auto timeout = std::chrono::steady_clock::now() + std::chrono::seconds(10);
            do {
                partition.update(sample_world, workers);
                if (std::ranges::all_of(partition.requested_chunks(), [&](const auto& entry) {
                        return sample_world.chunk_is_current(entry.first);
                    })) {
                    partition.update(sample_world, workers);
                    return;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            } while (std::chrono::steady_clock::now() < timeout);
            throw std::runtime_error("terrain edit failed to wake stationary generation");
        };
        wait_for_current();
        const auto edited_snapshot = *sample_world.try_get_chunk(edited_chunk);
        if (edited_snapshot.m_version == old_snapshot.m_version ||
            sample_world.data_revision() == old_data_revision ||
            view.selection_revision() != selection_before_edit ||
            other_view.selection_revision() != other_selection_before_edit)
            throw std::runtime_error("terrain edit failed to publish fresh data without rebuilding interest selection");
        if (!sample_world.remove_terrain_edit(edit))
            throw std::runtime_error("terrain self-check edit removal failed");
        wait_for_current();
        if (sample_world.try_get_chunk(edited_chunk)->m_version == edited_snapshot.m_version)
            throw std::runtime_error("terrain edit removal failed to regenerate a stationary request");
        log_info("terrain self-check: stationary edits and removal regenerated shared data without rebuilding selections");
        workers.shutdown();
    }

    log_info("terrain self-check: done");
}
