auto terrain_render::run_streaming_self_check(uint64_t seed) -> void {
    using terrain_system::chunk;
    using terrain_system::chunk_id;
    using terrain_system::world;

    log_info("terrain streaming self-check: starting (seed={})", seed);

    world             sample_world(seed);
    should_render_map should_render;

    const chunk_id coarse_id{.lod = 1, .z = 0, .y = 0, .x = 0};
    const chunk_id fine_id{.lod = 0, .z = 0, .y = 0, .x = 2}; // touches coarse_id's -X face
    const chunk_id unrelated_id{.lod = 0, .z = 100, .y = 100, .x = 100};
    should_render.emplace(coarse_id, 0.0);
    should_render.emplace(fine_id, 0.0);
    should_render.emplace(unrelated_id, 0.0);

    static_cast<void>(sample_world.get_or_create_chunk(coarse_id));
    static_cast<void>(sample_world.get_or_create_chunk(fine_id));
    static_cast<void>(sample_world.get_or_create_chunk(unrelated_id));

    // Cubic mode never borrows from a neighbor, no matter how the octree looks around it.
    chunk fine_chunk                 = *sample_world.try_get_chunk(fine_id);
    // Explicit surface fixture: procedural data here may be uniform and need no mesh dependencies.
    fine_chunk.m_content             = terrain_system::chunk_content::surface;
    fine_chunk.m_surface             = std::make_shared<terrain_system::chunk_surface_data>();
    const mesh_build_plan cubic_plan = plan_mesh_build(
        fine_id,
        fine_chunk,
        terrain_render::terrain_mesh_algorithm::cubic,
        should_render,
        sample_world);
    log_info("terrain streaming self-check: cubic plan has {} boundary neighbors (expect 0)",
             cubic_plan.boundary_neighbors.size());

    // Smooth mode must find exactly the one coarser touching neighbor (coarse_id), never the
    // same-LOD unrelated chunk, and the gate must require exactly that neighbor to be active.
    const mesh_build_plan smooth_plan = plan_mesh_build(
        fine_id,
        fine_chunk,
        terrain_render::terrain_mesh_algorithm::smooth,
        should_render,
        sample_world);
    const bool found_exactly_coarse_neighbor = smooth_plan.boundary_neighbors.size() == 1 &&
                                               smooth_plan.boundary_neighbors.front().id == coarse_id;
    log_info("terrain streaming self-check: smooth plan found exactly the coarse -X neighbor = {} (expect true)",
             found_exactly_coarse_neighbor);

    world missing_neighbor_world(seed);
    static_cast<void>(missing_neighbor_world.get_or_create_chunk(fine_id));
    chunk missing_neighbor_fine           = *missing_neighbor_world.try_get_chunk(fine_id);
    missing_neighbor_fine.m_content       = terrain_system::chunk_content::surface;
    missing_neighbor_fine.m_surface       = fine_chunk.m_surface;
    const mesh_build_plan incomplete_plan = plan_mesh_build(fine_id,
                                                            missing_neighbor_fine,
                                                            terrain_render::terrain_mesh_algorithm::smooth,
                                                            should_render,
                                                            missing_neighbor_world);
    log_info("terrain streaming self-check: absent coarse snapshot blocks fine plan = {} (expect true)",
             !incomplete_plan.inputs_available);

    std::unordered_set<chunk_id, chunk_id::hasher> active_ids;
    const bool                                     blocked_before_neighbor_active = !dependencies_satisfied(smooth_plan, active_ids);
    active_ids.insert(unrelated_id);
    const bool still_blocked_by_wrong_neighbor = !dependencies_satisfied(smooth_plan, active_ids);
    active_ids.insert(coarse_id);
    const bool unblocked_once_neighbor_active = dependencies_satisfied(smooth_plan, active_ids);
    log_info("terrain streaming self-check: dependency gate blocks until coarse_id active = {}, {}, {} "
             "(expect true, true, true)",
             blocked_before_neighbor_active,
             still_blocked_by_wrong_neighbor,
             unblocked_once_neighbor_active);

    // Cubic mode's empty dependency list must pass the gate unconditionally, with nothing active.
    log_info("terrain streaming self-check: cubic plan gate with nothing active = {} (expect true)",
             dependencies_satisfied(cubic_plan, {}));

    // A coarsest-possible chunk (LOD15) has nothing coarser to depend on, so it must always find
    // zero neighbors and pass the gate immediately -- this is what stops any dependency chain from
    // growing unboundedly and guarantees convergence within at most 15 LOD levels.
    const chunk_id    root_id{.lod = 15, .z = 0, .y = 0, .x = 0};
    should_render_map root_should_render{
        {root_id, 0.0}
    };
    static_cast<void>(sample_world.get_or_create_chunk(root_id));
    const chunk           root_chunk = *sample_world.try_get_chunk(root_id);
    const mesh_build_plan root_plan  = plan_mesh_build(
        root_id,
        root_chunk,
        terrain_render::terrain_mesh_algorithm::smooth,
        root_should_render,
        sample_world);
    log_info("terrain streaming self-check: LOD15 root has {} dependencies and gate={} (expect 0, true)",
             root_plan.boundary_neighbors.size(),
             dependencies_satisfied(root_plan, {}));

    // Toggling the algorithm must change the signature even though nothing about the chunk's own
    // data changed -- this is the entire mechanism that makes an F5 press force a clean rebuild.
    log_info("terrain streaming self-check: cubic vs smooth signature differ = {} (expect true)",
             cubic_plan.signature != smooth_plan.signature);

    if (!found_exactly_coarse_neighbor || incomplete_plan.inputs_available || !blocked_before_neighbor_active || !still_blocked_by_wrong_neighbor || !unblocked_once_neighbor_active)
        throw std::runtime_error("terrain streaming dependency check failed");

    // Drive the real asynchronous scheduler without creating a Vulkan device: uniform chunks
    // stage empty geometry immediately, exercising handoffs, budgets, and settled-state behavior.
    renderer               engine;
    render_scene           scene;
    terrain_render_manager manager;
    thread_pool            workers{2, 0, 15};
    chunk_id               parent{.lod = 1, .z = 0, .y = 0, .x = 0};
    bool                   uniform = false;
    for (int attempt = 0; attempt < 16 && !uniform; ++attempt) {
        parent.x = attempt * 4;
        uniform  = sample_world.get_or_create_chunk(parent).m_content != terrain_system::chunk_content::surface;
        for (const auto child : parent.get_childs())
            uniform &= sample_world.get_or_create_chunk(child).m_content != terrain_system::chunk_content::surface;
    }
    if (!uniform)
        throw std::runtime_error("no uniform streaming test region found");
    terrain_system::chunk_distance_map cover{
        {parent, 0}
    };
    uint64_t revision = 1;
    manager.set_work_limits({.main_thread_time = std::chrono::microseconds{1000}, .completions = 1, .submissions = 1, .commits = 1, .empty_stages = 1});
    const auto step         = [&] { manager.update_streaming(engine, scene, workers, sample_world, cover, &manager, revision, revision); };
    const auto active_count = [&] { return std::ranges::count_if(manager.m_tracked, [](const auto& entry) { return entry.second.active; }); };
    const auto settle       = [&](size_t expected) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{3};
        for (;;) {
            step();
            const auto parent_it     = manager.m_tracked.find(parent);
            const bool parent_active = parent_it != manager.m_tracked.end() && parent_it->second.active;
            size_t     children      = 0;
            for (const auto child : parent.get_childs()) {
                const auto it  = manager.m_tracked.find(child);
                children      += it != manager.m_tracked.end() && it->second.active;
            }
            if ((parent_active && children) || (children && children != 8))
                throw std::runtime_error("terrain handoff exposed a partial/overlapping octree cover");
            if (active_count() == static_cast<ptrdiff_t>(expected) && !manager.m_preparing && !manager.m_replan_requested && manager.m_dirty_components.empty() && manager.m_prepared && manager.m_prepared->next_job == manager.m_prepared->jobs.size())
                break;
            if (std::chrono::steady_clock::now() >= deadline)
                throw std::runtime_error("incremental terrain scheduler did not converge");
            std::this_thread::sleep_for(std::chrono::milliseconds{1});
        }
    };
    settle(1);
    cover.clear();
    for (const auto child : parent.get_childs())
        cover.emplace(child, 0);
    ++revision;
    settle(8);
    cover.clear();
    cover.emplace(parent, 0);
    ++revision;
    settle(1);
    const auto preparations = manager.m_preparation_count;
    const auto idle_begin   = std::chrono::steady_clock::now();
    for (int frame = 0; frame < 1000; ++frame)
        step();
    const double idle_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - idle_begin).count() / 1000.0;
    if (manager.m_preparation_count != preparations || !manager.m_in_flight.empty())
        throw std::runtime_error("settled terrain rebuilt plans or scheduled empty mesh tasks");
    manager.set_work_limits({.main_thread_time = std::chrono::microseconds{0}});
    cover.clear();
    ++revision;
    step();
    if (active_count() != 1)
        throw std::runtime_error("zero terrain budget did not pause streaming work");
    manager.set_work_limits({});
    settle(0);
    // A result for a released/replaced consumer must not publish into a different interest.
    terrain_render_manager::preparation_input stale_input;
    stale_input.final_cover.emplace_back(parent, 0);
    stale_input.interest_key       = &cover;
    stale_input.selection_revision = revision;
    stale_input.active_revision    = manager.m_active_revision;
    stale_input.algorithm          = manager.m_algorithm;
    manager.m_prepared_result      = manager.prepare_streaming(std::move(stale_input), sample_world);
    manager.m_preparing            = true;
    cover.emplace(parent, 0);
    ++revision;
    step();
    if (active_count() != 0)
        throw std::runtime_error("superseded preparation changed the active terrain cover");
    settle(1);
    // Continuous camera movement advances revisions while preparation is running. A lagging
    // plan for the same consumer remains useful; rejecting every revision would starve streaming.
    manager.m_prepared.reset();
    manager.m_dirty_components.clear();
    manager.m_replan_requested = true;
    const auto before_movement = manager.m_preparation_count;
    for (int frame = 0; frame < 32; ++frame) {
        ++revision;
        step();
        std::this_thread::sleep_for(std::chrono::milliseconds{1});
    }
    if (manager.m_preparation_count == before_movement || active_count() != 1)
        throw std::runtime_error("moving interest starved terrain preparation");
    settle(1);
    // Rejected upload admission releases its in-flight slot and leaves the active fallback intact.
    manager.m_in_flight.insert(parent);
    manager.m_pending.push_back({.id = parent, .signature = 0, .is_empty = false, .ticket = {}});
    step();
    settle(1);
    if (!manager.m_in_flight.empty())
        throw std::runtime_error("failed upload leaked a terrain mesh slot");
    workers.shutdown();
    const auto              begin = frame_work_budget::clock::time_point{};
    const frame_work_budget deadline(std::chrono::microseconds{10}, begin);
    if (deadline.wz_expired(begin + std::chrono::microseconds{9}) || !deadline.wz_expired(begin + std::chrono::microseconds{10}))
        throw std::runtime_error("CPU frame deadline boundary check failed");
    fmt::print("Streaming scheduler: atomic refine/coarsen, zero budget, empty-job elision, settled cache passed; idle {:.6f} ms/update\n", idle_ms);
    log_info("terrain streaming self-check: done");
}
