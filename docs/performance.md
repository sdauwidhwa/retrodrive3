# Performance findings

## Terrain update stutter (2026-12-17)

Status: measured, nothing fixed yet.

Method: a temporary harness loaded a new world and either flew the camera at 150 m/s or dug a tunnel (an extraction every 0.25 s while creeping forward), recording a profile for 20 s. Frame gaps were taken between consecutive `render_frame` zones on the render thread. The display ran at 240 Hz with VSync on.

### 1. Freeing mesh memory blocks the render thread (47 to 199 ms)

Every mesh owns a vertex buffer and an index buffer, each with its own `vkAllocateMemory` (`gpu_buffer`). When terrain switches level of detail, `renderer::flush_primary_mesh_retirements` frees a whole batch in one frame, two `vkFreeMemory` kernel calls per mesh. Measured single frames: 47, 81 and 199 ms, all inside that function. Creating a mesh costs 0.6 to 0.7 ms for the same reason (`primary_mesh_allocate_and_copy`). Drivers also cap the number of allocations, often at 4096 on Windows, which two per mesh can reach with a large terrain view. The flush also erases from the middle of a vector one entry at a time.

- Fix: sub-allocate mesh buffers from a few large memory blocks. Either the Vulkan Memory Allocator library (a new dependency, fetched like the others) or a small block allocator of our own.
- Interim: free under a per-frame time budget, or on a worker thread.

### 2. Each extraction stalls the main thread for 4.4 to 8.8 ms

`world::extract_sphere` estimates the removed volume by sampling the cascade signed distance at about 17,000 points, single-threaded, inside the gameplay tick on the main thread. At 240 Hz every dig misses at least one refresh; most frame gaps over 8 ms in the dig test matched a dig.

- Fix: split the sampling across workers. The result is a count of solid samples, so order does not matter and the tick stays deterministic. Alternatives: estimate from generated chunk densities, or sample fewer points.

### 3. Camera movement costs 1.4 ms per frame (up to 4 ms) on the main thread

Any change of the camera position marks the terrain interest's selection dirty, so `world_partition::update` redoes LOD selection, the data-ready cover and the request union every frame while moving.

- Fix: reselect only after the point of interest moves past a threshold, for example by snapping it to a grid finer than the smallest chunk. Moving the selection to a worker would also take it off the main thread.

### Unconfirmed: render thread not scheduled

In runs made while another game was running, the render thread sometimes started about 31 ms late (two Windows scheduler ticks) although its packet was ready. The pool runs one worker per hardware thread, plus the main and render threads. Reserving two hardware threads for those is a one-line change, but needs measuring again on an otherwise idle machine.

### Suggested order

1, then 2, then 3. For 1, choose between the library, our own allocator, or the interim fix first.
