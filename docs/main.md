# RetroDrive

Game targeting Linux and Windows, built natively on each system.

- vulkan 1.4
- GLFW
- GLM
- DXC (lib shipped with application, compile to SPIR-V at runtime)
- Jolt Physics
- web assembly engine (not planned)
- web assembly peripheral for player building wasm artifact (not planned)

## Executable source tags

Gameplay and presentation compile directly into the combined `client` executable. Project code is
not split into libraries. `cmake/source_tags.cmake` assigns `shared`, `client`, `server`, `test`, and
`entry` tags; each executable selects its source files from that catalog. Both production targets
compile the same `src/main.cpp`; the headless source set is a subset of the combined executable. An untagged translation
unit is a configure error. The build switches are CMake options, not executable arguments:

- `RETRODRIVE_BUILD_CLIENT=ON`: combined simulation/client executable and its graphics dependencies.
- `RETRODRIVE_BUILD_SERVER=ON`: dedicated `server` executable using shared/server sources.
- `RETRODRIVE_BUILD_TESTS=ON`: `retrodrive_tests`, plus `retrodrive_client_tests` when the client is enabled.

All default to ON. Production executables exclude test translation units and legacy self-check
includes. Test targets compile their selected project sources directly, with test support enabled.
Headless sources/PCH contain no Vulkan/GLFW includes; a configuration with the client disabled does
not fetch graphics dependencies or find Vulkan/DXC.

```powershell
cmake -S . -B build
cmake --build build --target client server retrodrive_tests retrodrive_client_tests -j 4
ctest --test-dir build --output-on-failure
```

When Python is available, CTest also runs the actual client/headless executables through matching
launch cases (`tests/launch_parity.py`), including errors and path flags, without opening a window.

For a dedicated build without graphics dependencies:

```powershell
cmake -S . -B build-server -DRETRODRIVE_BUILD_CLIENT=OFF -DRETRODRIVE_BUILD_TESTS=OFF
cmake --build build-server --target server -j 4
```

`client --build-id` and `server --build-id` print the same compatibility ID for the same source/configuration.
The SHA-256 content ID normalizes source line endings and includes the common chunk layout; it is
independent of executable bytes, OS, client/headless target, and test selection. Matching Windows and
Linux builds can therefore identify the same release. Server player registration rejects a mismatched
build ID or chunk size before allocating an identity. Every peer must use the same chunk size; it is
one CMake setting for all targets, not a per-client rendering option. Network transport remains future work.

Both executables support `--headless-simulate <ticks>` for a finite simulation smoke run without a
window/device. This does not listen on a network socket. For example:

```powershell
.\build\client.exe --headless-simulate 60
.\build\server.exe --headless-simulate 60
```

## Process arguments

The combined and headless binaries use one parser (`runtime/launch.cpp`) and the same non-graphical
mode dispatcher (`runtime/headless.cpp`). Every option below has identical syntax, validation,
ordering rules, and meaning in both binaries. Only opening presentation requires a client-enabled
build; `server` with no mode explains that requirement rather than attempting graphics startup.
`--help` lists the common interface. Host/join and save/load remain explicit placeholders until
their shared implementations are added; accepting those arguments does not start a network listener.

For example, either executable accepts the same host invocation:

```powershell
.\build\client.exe --headless-server 7777 .\saved_game\default --path-logs .\logs\host
.\build\server.exe --headless-server 7777 .\saved_game\default --path-logs .\logs\host
```

The runnable simulation smoke mode also accepts global paths before or after its mode argument:

```powershell
.\build\server.exe --path-logs .\logs\server --headless-simulate 60
.\build\client.exe --headless-simulate=60 --path-logs .\logs\client
```

All arguments are validated before dispatch. Build-ID/help queries do not initialize logging or
create directories; adding an unknown flag to either query is still an error. Launch modes, including
queries and finite simulation, are mutually exclusive. Values support both `--name value` and
`--name=value`; `--headless-server=7777 save_path` supplies its second value as a separate argument.
A separate option is not consumed as a missing value. To use a value beginning with `--`, use the
explicit equals form (or a relative path such as `./--folder`).

Each `--path-*` option may be supplied more than once; candidates are searched in the order
provided where that subsystem supports searching.

### Global

```
--help
--build-id
--path-assets     <path>
--path-shaders    <path>
--path-logs       <path>
--path-config     <path>
--path-saved-game <path>
```

`--path-saved-game` reserves a root folder for the future save system. Saving and loading are not
currently implemented.

### Launch game and enter main menu

No argument is needed.

### Launch game and load save

```
--load-game <path>
```

Recognized but not implemented; logs and exits.

### Create (initialize) saved game

```
--create-saved-game <path>
```

Recognized but not implemented; logs and exits.

### Launch game and join server

```
--multiplayer-join <ip>:<port>
```

Recognized but not implemented; logs and exits.

### Launch headless server

```
--headless-server <port> <save_game_path>
```

Recognized but not implemented; logs and exits. Launch-mode options are mutually exclusive.


## Application flow
### Menu

`app_mode::main_menu` is a real DOM tree (New Game / Load Game / Multiplayer / Quit), laid out and
interacted with every render frame, with no gameplay tick running beneath it. New Game constructs
an empty `game_state` and enters `in_game` in-process. Load Game logs that it is not implemented and
remains on the menu. The fixed-timestep accumulator is reset at the transition. Multiplayer logs
"not implemented yet" and stays on the menu. Quit calls `rendered_window::request_close()`.

### In game
`app_mode::in_game` — fixed simulation ticks (`gameplay/game_state.hpp`), shared terrain loading once
per application iteration, and client rendering (`gameplay/client_state.hpp`), reached by choosing
New Game from the menu.

### Headless
Not implemented yet. `--multiplayer-join`/`--headless-server` are recognized by the CLI parser (so they don't error as unknown options) — both log "not implemented yet" and exit before any window/renderer is created. Real networking is future work.


## Next multiplayer milestone

There should be one shared server runtime, selected by arguments in the combined or headless build.
The immediate missing gameplay interface is authoritative replication: `take_command_results(player)`
currently returns a private acknowledgement, including IDs and an extraction estimate, but not the
terrain edit payload another client needs. Add an ordered server edit stream and a tick-boundary
snapshot (seed, event watermark, and edits). Client replay must preserve supplied server IDs rather
than allocate new IDs or rerun requests as an authority. Late join applies a snapshot and then events
after its watermark.

Put a portable, bounded message codec around that model, then connect it to the shared transport.
Do not transmit C++/GLM/variant memory layouts across Windows/Linux. The first live check is one
headless host and two clients: build/chunk handshake before player allocation, one brush operation
visible on both clients, late-join catch-up, duplicate-request rejection, and disconnect during
terrain work. Transport and save persistence are not implemented by CLI unification.

## Simulation commands and session ownership

`game_state` owns authoritative terrain and optional physics. Its terrain accessor is read-only to
clients. `client_game_object` / `client_game_object_registry` are the client component/transform tree
and live in `client_state`, including interpolation and render/physics bindings. Their pool handles
are local presentation references, not server/network entity IDs.

The server designates player, accepted-command, and terrain-edit IDs. A client request contains its
connection-local sequence and a typed payload, with no proposed world/command identity. The caller
supplies the authenticated server-assigned player identity separately. Local play submits directly
through this same ingress in the combined process. Ingress validates membership, sequence, payload,
and queue capacity without mutating terrain. The next fixed simulation tick applies the accepted
batch in server receipt order, before physics, and returns server IDs and the actual applied tick.
Clients collect only their own results. Disconnect removes queued requests/results; reconnect gets
a new player ID. IDs and sequences are scoped to a game session. A closed session rejects commands.

`task_group` owns callback lifetimes on the shared application worker pool. Each terrain loader and
client mesh manager has a group; they attach to the owning game session's parent group. A client can
cancel independently, while closing the game closes/joins every dependent group before world storage
is destroyed. Closing releases unstarted callback captures immediately, cooperatively signals running
jobs, and waits for those callbacks/captures to finish. Pool shutdown drops queued tickets and rejects
new submissions. Exceptions from scoped jobs are reported back to the owner instead of escaping a
worker. The application no longer shuts down the whole pool when a session ends.

The mesh manager's explicit close also cancels pending uploads, hides/removes render objects, and
retires active/staged GPU meshes on the render thread. Call it before releasing the client/renderer;
RAII task-group cancellation remains the fallback on all destruction paths.

## Gameplay world and terrain
The world is generated by a seed.  
The earth is made of cylinder (links, diameter ~30km) and sphere (junctions, diameter ~50km, average distance 150km). In large scale, they form a web. (No constant direction of up and direction of gravity. Don't bother implement and design gravity for now.)  

Current attempt is v4 direct cascade compute.


The world is represented by a cubic density field of 16 LODs. Chunks default to 32^3 cells; a
compile-time 16^3 configuration is also supported. The dimensions below describe the default.

**upward, coarse, large**   
LOD15 **Root chunk** 8192m cell, 262144m chunk  
...  
LOD0  **Leaf chunk, canonical** 0.25m cell, 8m chunk  
**downward, detailed, precise, small**   



The canonical terrain is a continuous, deterministic signed-distance field plus an ordered sparse
set of terraform CSG commands. Generated chunks are disposable caches of that field, not canonical
world state. A request for one LOD creates exactly that chunk and never materializes descendants.

LOD15 contains the topology field. LOD12 adds a bounded continuous noise band, LOD9 adds a smaller
band on top of LOD12, then LOD6, LOD3, and LOD0 repeat the pattern. Each band is introduced linearly
over the three LOD steps leading to its checkpoint: for example, LOD14 and LOD13 sample the LOD12
band at one-third and two-thirds strength before LOD12 reaches full strength. Chunks evaluate these
continuous bands directly at their own world-space lattice positions; intermediate chunks never
depend on materialized checkpoint chunks. Each checkpoint uses two continuous noise octaves,
visibly shaping the surface while retaining its large-scale silhouette.

Each surface chunk stores an (N+1)^3 signed-distance vertex lattice for its N^3 mesh cells, where
N is the configured chunk size. Gameplay density is separate: an N^3 cell-centred volume-fraction
approximation derived from the eight
surrounding signed samples. Chunks proven uniformly open or solid store only that classification.


Marching tetrahedra transforms signed-distance samples into a rendered mesh. Same-LOD borders share
identical global lattice positions. At a mixed-LOD face, the fine mesh samples the coarse face's
piecewise-linear field, so both sides agree on the boundary zero crossing. Edge and corner contacts
choose the coarsest incident field canonically, removing the ambiguity where several LODs meet.
The face constraint fades smoothly over four fine cells instead of producing a one-cell ridge. Its
coarse field is continued with the boundary cell's one-sided normal derivative, so the blend keeps
the incoming surface slope instead of extruding a flat shelf that can form humps or closed holes.
Transition geometry stays inside its owning chunk; there are no overlapping face skirts. LOD0 will
also provide collision meshes.
The gameplay will also interact with the non-canonical non-leaf chunks (check if game object is in large open space).  

Sparse sphere CSG edits change the canonical terrain and invalidate only intersecting cache entries.
`world::extract_sphere` returns an approximate pre-edit solid volume in cubic metres; multiplying by
the selected material's bulk density yields an approximate extracted mass. In the current spectator
demo, left click extracts a 3m-radius sphere eight metres ahead and middle click deposits one.
F4 toggles terrain debug coloring through two complete rainbow cycles from LOD0 to LOD15; retained
active-cover chunks are colored too, making any accidental overlap directly visible.

### Generation meta
Generation metadata is immutable topology acceleration: deterministic junctions and links plus a
BVH cached per LOD15 root. It can always be discarded and regenerated from the seed. Terraform
commands are indexed by intersecting root but remain separate persistent state. Chunk workers take
immutable snapshots, compute outside world locks, and publish only if their edit revision remains
current.

Deterministically generated terrain data use a common `generate_*` factory shape with immutable
results. Keyed results use `deterministic_generation_cache`, which runs different keys concurrently
but lets identical requests share one in-progress result. The reused data is:

- root topology and its BVH, keyed by world seed and LOD15 root;
- transient chunk builds, keyed by chunk id and captured edit revision, before publication to the
  world's durable chunk cache;
- chunk-local value-noise lattice blocks, generated once per active octave and reused across all
  33x33x33 SDF samples without entering a global cache.

Terrain attention schedules cold LOD15 root topology as independent prerequisite jobs and admits a
chunk only after observing that its root data is ready without blocking. Root and chunk work use
separate bounded admission windows sized from the worker count (with a 64-job minimum), and their
queued and running phases are tracked separately so obsolete queued work can be discarded while
active work continues to count against admission. There is no fixed per-update submission throttle.

`game_state` owns the terrain world, loading requests, generation scheduling, and generated chunk
cache (`gameplay/terrain.hpp`). Simulation consumers and clients register separate interest handles,
each with its own POIs, desired octree leaves, and data-ready fallback cover. The loader unions chunk
requests across consumers and generates each id once; that union is not a visual cover. Releasing a
client's interest leaves any shared simulation or other-client demand intact. Interest registration,
updates, release, and loader servicing run on the owning game thread.

The client publishes its camera position through its interest handle before loading is serviced.
Fixed gameplay ticks do not read the camera or run the loader. Loading runs once after catch-up ticks,
including on iterations with no fixed tick. Unchanged POIs retain their selections and priority order;
job completions, chunk publications, and edits wake loading without requiring camera movement. A
settled loader returns without scanning the generated cache.

Each interest selects octree leaves in axis-aligned cubic distance bands around its points of
interest, keeping face-, edge-, and corner-touching leaves within one LOD. It also requests their
small ancestor closure, coarsest first. A data-ready parent stays available until every child subtree
can replace it; this says nothing about GPU readiness. `client_state` owns its terrain render manager,
CPU mesh jobs, uploads, and visible cover. Mesh workers consume immutable versioned chunk snapshots
and never generate or mutate gameplay terrain. The renderer keeps the old GPU-ready cover until every replacement mesh
is ready, then switches parent/child geometry in small atomic octree transactions. It advances only
one octree level per transaction, so fine terrain does not wait for an entire LOD15 root. Replacement
meshes remain off-scene while staging. Face-, edge-, and corner-touching transactions switch
together, and mixed-LOD meshes linked by a coarse-boundary dependency commit in the same frame.
Retired scene records are hidden immediately even though their destruction is deferred for
frames-in-flight safety. Generation work is bounded and retained across POI changes, so continuous
spectator movement cannot starve fine LODs.

A single client preparation job builds cover/dependency transactions from immutable snapshots.
Ancestor closures, unaffected mesh plans, and replacement groups are cached across preparations;
unchanged frames do no cover reconstruction. Completed meshes wake only their affected connected
transaction. Preparations from a slightly older camera revision remain useful for the same consumer,
so moving every frame does not starve streaming. Old prepared maps are also released on workers.
Session task groups finish callbacks before the client/game state is destroyed.

`terrain_render_manager::set_work_limits` controls a cooperative main-thread deadline (2 ms by
default), completions (16), mesh submissions (16), atomic commits (64), and uniform empty stages (256)
per update. Uniform chunks stage immediately without mesh jobs or borrowed boundary plans. The old
visible cover remains until all members and exact coarse dependencies of a connected replacement
are ready. A connected commit is indivisible and may finish beyond the deadline; the next component
waits until another frame. A zero time budget pauses streaming work.

Smooth extraction emits indexed triangles directly, reusing the seven tetrahedral lattice edge
types in two rolling planes and sharing exact-zero lattice vertices across incident edges. It
avoids triangle soup, per-vertex hash allocations, and a production weld pass. Reference extraction
is retained for display-free geometry/topology checks.

To try smaller chunks with matched world-space LOD transition distances and requested root extent:

This is a **CMake build option**, not a game command-line option. Run the following in PowerShell
from the repository root, with the game stopped. Passing `-DRETRODRIVE_TERRAIN_CHUNK_CELLS=16` to
`client.exe` or adding it to VS Code's launch `args` causes `unknown_application_option`.

```powershell
cmake -S . -B build -DRETRODRIVE_TERRAIN_CHUNK_CELLS=16 -DFETCHCONTENT_UPDATES_DISCONNECTED=ON
cmake --build build --target client -j 4
.\build\client.exe --path-assets .\assets --path-shaders .\src\graphics\shaders
```

Alternatively, press F5 after configuring/building; leave `.vscode/launch.json` arguments unchanged.
CMake remembers the setting in `build/CMakeCache.txt`, so subsequent normal builds retain it.
Verify `Terrain chunks: 16 cells per axis` in the F3 debug overlay. To switch back, repeat the first
two commands with `RETRODRIVE_TERRAIN_CHUNK_CELLS=32`.

Cell spacing at each LOD stays unchanged; 16-cell chunks have half the
physical width. LOD transition distances use the 32-cell reference width, and smaller roots tile the
same world-space root box, including negative-coordinate boundaries. Smaller chunks therefore do
not gain performance by reducing requested coverage. The F3 overlay shows the active chunk size.
Client and server builds must choose the same value; incompatible layouts are rejected at player admission.














## Rendering

The primary deferred pipeline uses bindless material texture arrays with a shared sampler. Renderer handles and descriptor-array indices are process-local residency state, not persistent asset IDs.

### Shader compilation
Use HLSL, compile to SPIR-V in runtime. Ship the DXC library with the application.

### rendered_window
A package of a window and a swapchain.

### rendered_scene

A GPU-free collection of CPU render-object records, separated by pipeline and referenced through
generation-checked handles. The scene stores high-precision object anchors but has no single origin:
each submission supplies its own `render_origin_world`, `render_to_clip`, and camera position in
that render-local frame, so multiple views can render one scene from different nearby origins.


### gpu_render_view

A collection of intermediate resources required to avoid conflicts between concurrent rendering.
It does not own the final render target, allowing scenes to be stacked, such as an inventory item
preview over the main view. Future views may share resources to save memory at the cost of waiting
on one another.

### pipeline_primary

Deferred rendering split into meshing, shading, and lighting. The G-buffer stores the shading kind
and material slot plus interpolated surface attributes. Mesh-local AABBs are transformed and
frustum-culled per view before drawing.

Mesh upload can also go through a thread-safe producer queue (`renderer::queue_primary_mesh_upload`)
instead of the blocking call: CPU mesh arrays are prepared off-thread and uploaded on a later render
tick in priority order (larger priority first, FIFO among equal priorities). Vulkan work stays
render-thread-only. A per-frame byte budget (8 MiB) and cooperative CPU time budget (1 ms) limit
upload work per tick. `set_primary_mesh_upload_time_budget` changes the time allowance; zero pauses
uploads. A first indivisible upload may exceed either budget so it cannot starve; a separate configurable backlog limit (256 MiB by default)
rejects new work with an invalid ticket before queued CPU storage can grow unbounded. Tickets expose
queued/uploading/ready/failed state and support cancellation; a replaced mesh's buffers stop being
recorded immediately and are only actually freed once submission fences prove prior GPU use has
completed.

#### mesh_simple

Positions, normals, tangents, and texture coordinates remain float. Vertex tint is packed RGBA8;
the categorical 16-bit material slot is flat across a triangle, with `0xffff` selecting the
rendered object's fallback material. A renderer material slot is transient runtime state (bindless
atlas residency), never a persistent asset identity — any system with its own material IDs (saved
or otherwise) must resolve them to a currently-resident slot before mesh upload.

#### shading_simple_pbr


### pipeline_simple
Simple forward pipeline.



## Input

### input_state
Real per-frame keyboard/mouse state (down/pressed/released, mouse position, scroll delta), polled once per rendered frame rather than reacted to per-event.

### ui_action_map
Named UI actions (confirm, cancel, focus next/previous) bound to keys/mouse buttons, so UI code queries "was this action pressed" instead of hardcoding raw key codes. Not a general rebinding system.

## UI

A DOM-style box-layout tree, screen-space, rendered through the existing simple/forward pipeline.

### dom_tree / dom_node
Nodes are box or text. Interaction state (hover/press/focus) is kept per-node and survives the layout being fully recomputed every frame. Event handlers (click, hover, drag, key) bubble from wherever an event targets up to the nearest ancestor that has one set, the same as a DOM event bubbling from its target.

### dom_layout
Two-pass layout: width flows top-down (fixed, fill-parent, or flex-grow/flex-shrink for row children), height flows bottom-up (text wraps against its resolved width; a box sums or maxes its children depending on stack direction). Always a full recompute, never incremental — not needed at this engine's UI scale.

### dom_interaction
Hit-tests the mouse once per frame and dispatches hover/click/drag/keyboard-focus from it. A capture scope can also be installed to hear every frame's input regardless of where it landed — the mechanism a dropdown/popover menu needs for "click or drag anywhere else closes me."

## Diagnostics

Two deliberately separate, thread-local runtime components — every thread owns its own data, nothing shared/locked on the hot path. Log and perf output share one per-thread id, so a log file and a trace can be correlated to the same thread.

### Perf

Profiling starts disabled. **F6** starts one global capture in either the menu or gameplay;
**F7** stops it, opens the native timeline, and writes reports to the configured log directory. **F8**
opens/closes the timeline independently. Starting an active capture is
an idempotent no-op; stopping an inactive capture writes nothing. Normal shutdown and exception
unwinding stop any active capture after background workers join. The F3 overlay shows recording
status. There are no automatic per-thread trace dumps.

The native timeline (`perf/timeline.hpp`) displays an immutable snapshot of the last stopped capture
inside the game/menu, using the existing batched UI renderer and font atlas. It does not parse the
exported JSON or inspect live worker buffers. Old snapshots remain valid while a new capture reuses
producer buffers; inspection also works when file export fails.

- Wheel over the graph zooms around the cursor's time. Drag pans horizontally and vertically.
- Shift+wheel, wheel over thread labels, or the right scrollbar scrolls through thread lanes.
- Click a bar to retain its source location, inclusive/self time, context/task ids, and chunk data.
- **Depth − / + / All** changes the number of marked CPU stack levels displayed per thread, counting
  the outermost scope as level one. The default is All. GPU/queue rows, captured events, exports, and
  self times are unaffected; deeper CPU levels remain available by increasing the limit.
- Click a thread label to collapse/expand its lane. **C**, **G**, and **Q** toggle CPU, GPU, and queue
  lanes; queue lanes start hidden. GPU/async overlaps get separate rows, outside the CPU scope stack.
- **Home** fits the capture; **F8** or **Esc** closes the inspector. The toolbar provides record/stop,
  fit, lane filters, and close buttons. **F6** starts a new capture and hides the inspector.

The inspector consumes game/menu input while visible, including its closing frame. Camera mouse
history is maintained so closing it does not cause a look-direction jump; simulation and loading
continue normally. Cursor coordinates are scaled from window units into framebuffer pixels. Visible
intervals are culled and subpixel bars coalesced, with a bounded geometry budget and explicit counts
for deferred bars. These display reductions do not discard capture data. Native 16-pixel font sizes
preserve the bitmap atlas's one-pixel strokes. Small windows use a compact fallback.
The renderer waits for a frame slot's fence before exposing its writable UI upload ring, so drawing
the inspector cannot overwrite UI vertices still in use by the GPU's previous submission.

`perf/capture.hpp` exposes `start_perf_capture(options)`, `stop_perf_capture()`, and
`active_perf_capture_id()` for other callers, including headless tools. Stop returns paths and
success/loss counts. Every session has unique `perf_capture_<epoch-ms>_<id>` filenames:

- `.json`: one combined Chrome Trace Event Format timeline, suitable for Perfetto UI.
- `.csv`: accumulated marked paths across all threads, sorted by descending self time.
- `.threads.csv`: the same measurements separated by thread.

Tables contain kind, execution context, thread count, source location, calls, clipped calls,
self/inclusive elapsed milliseconds, mean/max call duration, distinct execution units, and self
milliseconds per unit. Paths are identified by the source location and label at **every** marked
ancestor, so repeated labels do not collapse unrelated callers. CSV strings and trace metadata are
escaped, including Windows paths, quotes, and control characters. Filter `kind=cpu` for computation
paths, `wait` for marked blocking calls, and `task_queue` for submission-to-start latency. Durations
are wall-clock elapsed time, including preemption, rather than measured CPU cycles. Worker totals
can exceed capture duration because workers run concurrently. Parent inclusive totals overlap
children; self time subtracts only direct marked children on that same thread.

CPU markers use only `std::source_location` at the marking call site. `perf_zone_cpu zone;` uses
the function name; `perf_zone_cpu zone("label");` supplies a stable literal label. The CPU stack
contains only explicit markers. There is no native stack capture or symbol resolution; cpptrace
remains confined to exception/termination diagnostics. Mark whole phases, not individual cells.
Chunk coordinates, LOD, revision, and task metadata propagate to nested phases unless overridden.

`perf_execution_scope` maintains a scoped thread-local context (`frame`, `tick`, `async_task`, or
`other`) and restores the previous context on exit, including exceptions. Worker submissions carry
stable task names, source sites, unique task ids, priority, submission time/thread, and originating
execution context. The worker records queue latency on separate async tracks and task execution on
its CPU track. Queue spans are emitted when a task starts; pending tasks that never start during the
capture have no queue span. Cross-thread task flow links preserve causality without inventing synchronous stack
frames. Tick work keeps its enclosing frame id; async work keeps its originating frame/tick ids.

A short per-thread mutex protects the active marked stack and event buffer. Only first thread
registration and global controls use the controller lock. Start adopts scopes already running on
other threads; stop snapshots open scopes immediately without waiting for them to finish. Boundary
scopes are clipped and labeled, and mean/max values for them describe only the observed interval.
A restart adopts still-running scopes into the new session without carrying previous events over.
Worker buffers survive thread exit until their current session is exported. The default capacity is
16,384 events per thread, configurable through `perf_capture_options`. Once full, new events are
dropped while existing events still close correctly. Reports expose dropped counts and mark partial
aggregate rows `truncated`; missing children can inflate a partial row's reported self time.

GPU timestamp queries record only for captured frames. Results carry their submitting session and
frame context, are exported on separate GPU lanes, and cannot leak into a later capture. GPU/CPU
alignment remains an approximation based on readback time. GPU submissions whose results have not
been read back at stop are absent; stopping does not introduce a device-idle wait to collect them.

Run the display-free profiler regression and serialization checks with:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tests/profiler_capture.ps1
```

This also checks native timeline navigation, stable GPU row layout, clipping, modal input reset,
snapshot isolation, UTF-8 labels, and the real atlas/UI batch path without a Vulkan device. It writes
`build/profiler_checks/perf_timeline_preview.ppm`, a software layout preview from those same batches.
`build/retrodrive_client_tests.exe --timeline` runs the timeline checks directly. Test environment
variables are supported by the test executable, not the production client.

For a real terrain/meshing self-check capture without opening a window, run `build/retrodrive_client_tests.exe` with
`RETRODRIVE_PROFILE_TERRAIN_SELFCHECK=1`. This enables 65,536 events per thread for 32-cell chunks
or 262,144 for 16-cell chunks, and prints the three report paths. `RETRODRIVE_TERRAIN_SELFCHECK=1` continues to run without enabling
recording. Profiling overhead is included in timings measured while recording.

For a focused CPU mesh benchmark, run `build/retrodrive_client_tests.exe` with
`RETRODRIVE_TERRAIN_MESH_BENCHMARK=1`. It generates fixed LOD11?14 world regions before timing,
then repeats cubic/smooth conversion, including mixed-LOD contacts. A 16-cell build tiles each
32-cell reference region with eight chunks at identical cell spacing. CSV output separates per-job
latency from aggregate region work and geometry counts. Parallel runs process 64 reference regions
with one, four, and up to 32 workers. Generation, GPU uploads, and renderer bookkeeping are excluded.
`terrain_mesh_regions.csv` and profiler stage reports are written under the working directory.
These isolated timings do not measure game FPS.

Run both configurations and their correctness checks with:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tests/terrain_performance.ps1
```

This writes `build/terrain_comparison/comparison.csv`, per-size generation/streaming summaries, and
trace reports, then restores and rebuilds the original chunk-size setting, including on failure.
It checks generation, cover/LOD balance, negative-boundary root extent, indexed-vs-reference surface
positions, exact-zero cuts, normals/manifold topology, mixed-LOD seams, atomic budgeted refine/coarsen,
stationary cache reuse, moving interests, stale consumers, failed upload admission, and zero budgets.
Payload memory figures exclude maps, scheduler records, and GPU allocations. Cubic meshes intentionally
wall off chunk edges, so smaller chunks can increase their triangle count even for matching regions.

Smooth markers separate `mesh_sample_field`, `mesh_polygonize`, `mesh_finalize`, and `mesh_pack`.
`prepare_task`/`prepare_streaming` contain worker cover selection, plan invalidation, and graph assembly;
main-thread markers show snapshot admission, completions, and commits separately. `mesh_weld_reference`
appears only in correctness checks of the old extraction path.

### Log
Best-effort durable even under low-memory conditions: formats without heap allocation and flushes immediately, since a logging call must never itself become a new failure.
