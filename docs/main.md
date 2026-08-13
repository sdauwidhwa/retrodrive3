# RetroDrive

Game targeting Linux and Windows, built natively on each system.

- vulkan 1.4
- GLFW
- GLM
- DXC (lib shipped with application)
- Jolt Physics
- web assembly engine
- web assembly peripheral for player building

## Process arguments

Each `--path-*` option may be supplied more than once; candidates are searched in the order
provided where that subsystem supports searching.

### Global

```
--path-assets     <path>
--path-shaders    <path>
--path-logs       <path>
--path-config     <path>
--path-saved-game <path>
```

`--path-saved-game` names a folder that may eventually contain multiple saved games, not one save
itself. The menu currently resolves its single placeholder slot beneath the first such folder.

### Launch game and enter main menu

No argument is needed.

### Launch game and load save

```
--load-game <path>
```

Reads `<path>/terrain/world.meta` and refuses to enter the in-game loop if it is missing or was
written by an incompatible build (see "Terrain save compatibility" below) — the CLI path lets that
failure propagate and exit rather than falling back to the menu.

### Create (initialize) saved game

```
--create-saved-game <path>
```

Writes `<path>/terrain/world.meta` (a fresh random seed and the current build tag) and exits before
creating a window or renderer — this alone is enough to make the path loadable via `--load-game` or
the menu's Load Game button afterward.

### Terrain save compatibility

**No backward compatibility, by explicit choice.** Every terrain save embeds a build tag — a hash
of the source files that define the save format and the deterministic-regeneration contract it
depends on (generation algorithm, edit-record semantics, coordinate math, the persistence code
itself), computed by CMake at configure time from their combined content
(`engine/world/terrain_build_tag.hpp`, generated, not checked in). Loading a save whose stored tag
doesn't match the current build's tag exactly is refused outright — there is no version negotiation
and no migration path. Editing any of those source files silently invalidates every existing save;
there is no version number to remember to bump.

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
interacted with every render frame, with no gameplay tick running beneath it. New Game and Load
Game resolve the same placeholder slot under `--path-saved-game` and invoke `create_new_game` or
`load_game`; both functions are currently no-op stubs, so both buttons construct an empty
`game_state` and enter `in_game` in-process. The fixed-timestep accumulator is reset at the
transition. Multiplayer logs "not implemented yet" and stays on the menu. Quit calls
`rendered_window::request_close()`.

### In game
`app_mode::in_game` — the fixed-timestep loop (`gameplay_tick`/`render_tick`, see `engine/gameplay/game_state.hpp`) reached either by choosing New Game/Load Game from the menu, or directly via `--load-game`.

### Headless
Not implemented yet. `--multiplayer-join`/`--headless-server` are recognized by the CLI parser (so they don't error as unknown options) — both log "not implemented yet" and exit before any window/renderer is created. Real networking is future work.

## Multiplayer

**Principle, not a protocol design.** `game_state` (`engine/gameplay/game_state.hpp`) owns simulated
state but no live renderer, window, UI, filesystem path, or transport/session object. It should
remain free of networking transport types as those are introduced. `gameplay_tick(state,
fixed_dt)` is the fixed-cadence simulation entry point; client-local camera state and `render_tick`
remain presentation concerns.

This separation keeps a future headless server tractable: it can construct a `game_state` and drive
`gameplay_tick` without a window, renderer, camera, or DOM tree. `--headless-server` remains a stub
until that entry point is implemented.

Forward-looking, kept minimal for now: any future networked object needs an explicit **authority** — which peer's simulation is currently the source of truth for it — but that's data that lives alongside game state (e.g. per-`game_object` or per-subsystem), never a field baked into `game_state`'s own types. Wire protocol, snapshot/delta serialization, and prediction/reconciliation are all explicitly deferred — not designed here.

## Gameplay World

### Terrain

Minecraft-style: a cell is air or exactly one solid `terrain_material` (`stone`/`dirt`/`sand`/
`ore_iron`/`ore_copper`) — no density field, no interpolation, no per-cell metadata beyond that.
Ore, player structures, and ships are separate live `game_object` systems; terrain only relates to
them through collision, excavation, and explosion, never by storing anything about them. There is
no heightmap at any resolution — every level is true 3D volumetric occupancy, so overhangs, caves,
and small round bodies are representable from every direction even though gravity's *force* isn't
simulated yet (see Gravity and Temperature below).

**World topology** (`terrain_topology.hpp/.cpp`): the world is not a planet. At large scale it is
uniform — a "sponge/web cluster" of exactly 3 root biomes: `void_space`, `cylinder` (a solid,
gently-curved ~30 km-diameter tube — the whole cross-section is diggable material, not a hollow
shell), and `conjunction` (a bulbous hub where cylinders meet). Nothing here is ever stored as a
chunk or a precomputed graph — every query is a pure function of `(seed, position)`:

- A **junction lattice** — a coarse spatial hash grid (`junction_lattice_cell_size`, 2¹⁸ m) with
  probabilistic per-cell occupancy and a jittered position kept strictly inside its own cell, so a
  fixed-ring neighborhood search (`junctions_near`) is exact and bounded. This layer exists
  *before* any classification, per the design requirement that drove it: classification is derived
  from distance/direction to the nearest junction and cylinder, not from a separately materialized
  global graph.
- A **cylinder graph** over that lattice: two junctions found within the same bounded neighborhood
  are connected by one deterministic hash roll of their canonically-ordered pair
  (`wz_junctions_connected`) — symmetric and O(1) per candidate pair, the accepted cheap stand-in
  for an unbounded k-nearest-neighbor graph. Each edge's axis is a quadratic Bézier with a
  deterministic per-edge bend offset (`cylinder_bend_offset`) — "slightly curved and bendable," not
  a rigid straight segment — and its nearest-point query (`nearest_point_on_cylinder_axis`) is a
  chord-projection initial guess plus 2 fixed Newton iterations, clamped at both ends for
  capsule-like rounded caps where a cylinder meets its hub.
- An 8-entry **fractal displacement pyramid** (`refine_topology_depth`) — coarsest cell 4096 m down
  to finest 0.25 m, factor 4 per level, amplitude a fixed 0.375× that level's own cell size — refines
  the raw hub/cylinder depth signal one level at a time, each level's noise contribution gated by
  how close the *parent* level's already-resolved depth is to that level's own boundary band, not
  independent-octave summing. A zero gate leaves depth bit-identical, so a one-shot query
  (`sample_topology`, used by tests and by the coarsest LOD level's own root query) can stop the
  instant nothing is left to refine.

**An 8-level LOD pyramid, one generator, real parent→child data dependency.** A chunk is always
`terrain_layout_params::cells_per_chunk_axis` (32) cells per edge at every level. Level 0 (the
*leaf*) is 0.25 m cells / 8 m chunks — the only level that is ever meshed for physics collision,
carries fbm cave/surface-band/ore texture (`classify_detail_material`), or is directly editable.
Level `level_count-1` (the *coarsest*, level 7 by default) is 4096 m cells / ~131 km chunks. Every
level in between is `leaf_cell_size × level_ratio^level` (`level_ratio` = 4, matching the topology
pyramid's own factor), topology-depth-only like the old "macro" tier (`classify_macro_material`,
zero fbm calls). `terrain_layout_params::level_count`/`level_ratio` and `terrain_streaming_params::
radius_chunks_per_level` (one radius per level, index 0 = leaf) are the only per-level knobs;
`terrain_lod` itself is a plain level index (0 = leaf), not an enum — there is no per-level
algorithm beyond "which cell size, and does classification add fbm."

Each level's own pyramid step maps 1:1 onto the topology pyramid above it
(`pyramid_level_index_for_terrain_level`: coarsest terrain level ↔ coarsest pyramid entry, ...,
leaf ↔ finest pyramid entry). Generation walks the levels **coarsest-first** each tick
(`terrain_world::update_streaming`): the coarsest level has no parent and resolves a fresh
junction-lattice/cylinder-edge query per chunk exactly as before, refining raw depth by one pyramid
step. Every other level instead reads its *single covering parent chunk's already-resolved depth
field* (`terrain_chunk::depth_field`, a compact per-cell `{hub_depth, cylinder_depth, hub_center}`
at float precision — full double-precision storage was observedly enough to reach multi-gigabyte
resident memory at this cell count), trilinearly samples it at the child's exact finer position
(clamped at the parent chunk's own cell-index bounds rather than reaching into a neighboring parent
chunk, trading a small, bounded, still-continuous approximation right at a parent-chunk boundary
for not needing a whole second cross-chunk halo purely for generation), and adds exactly one more
pyramid refinement step on top. A level below the coarsest simply cannot start generating until its
parent chunk reaches `cells_ready` — never re-derives a coarser noise term from scratch, and by
construction the leaf surface is always a refinement of what every coarser level already shows,
never an independently-rolled value that could diverge from it. This is also the direct fix for the
old 2-level system's startup cost: a handful of small, cheap chunks per level (radius ~4-6 chunks
each) replaces one enormous single-tier macro radius, while extending visible range to the
coarsest level's ~131 km chunks.

**Meshing** (`terrain_mesher.hpp/.cpp`) is naive per-face culling: one duplicated quad per exposed
solid/air boundary, no vertex welding — greedy meshing is a valid later optimization on the same
face list, not required. Each face gets a real per-triangle categorical `material_slot`
(`mesh_simple.hpp`'s existing bindless mechanism — see `#### mesh_simple` under Rendering below),
not a shared tint. Each `terrain_material` is bound to a real photo (`assets/flat-textures`) via
`graphics_asset_manager::upload_photo_material` (`game_state.cpp`'s `initialize_game_state`), with a
full CPU-built mip chain and a procedurally-derived normal map
(`generate_normal_map_from_albedo`) per level, and each material's own sampler (mip/anisotropy
tuned to that texture) travels with it in the bindless atlas. Texture tiling is a fixed real-world
frequency (`k_texture_tile_meters`), not tied to cell size, so the same photo's apparent grain size
looks consistent whether it's covering a tiny leaf-level face or a huge coarse-level one — safe
against the resulting larger repeat counts on coarse faces specifically because of that
mipmapping/anisotropic filtering. A chunk meshes **as soon as its own cells are ready**, using
whatever real same-level neighbor data already exists (`terrain_world::build_halo`) — it does not
wait for every neighbor first, and never consults a coarser level's guess for a missing one either.
A face whose same-level neighbor isn't resident yet is always generated **closed** (capped solid),
never left open: `mesh_terrain_chunk`'s boundary rule treats a missing halo entry as solid, so the
worst case is a temporary, self-correcting extra wall where a tunnel actually continues, not a hole
into the void. `terrain_world::bump_same_level_neighbor_generation` re-triggers a remesh of a
chunk's same-level neighbors the moment its own cells become ready, which is what upgrades a capped
face to the real boundary shortly after. (An earlier version of this instead hard-gated meshing on
every same-level neighbor being ready — removed after it turned out to reintroduce holes a
different way: a chunk waiting on a neighbor that itself could never become eligible to mesh, e.g.
one generated only to serve as another chunk's padding halo, would never mesh at all.) Each level's
generation radius is still `radius_chunks_per_level` **+ 1** — one extra ring, generated but never
meshed — purely so the outermost *meshed* shell usually has real neighbor data to mesh against
rather than a capped guess. A parent-level chunk's mesh additionally excludes every cell covered by
a child-level chunk that currently has a **live render object** (`mask_parent_grid_for_resident_
children`/`collect_resident_child_chunks`) — checking the child's cells being ready instead, as an
earlier version did, masks the parent well before the child itself actually renders anything there,
and if that particular child was only ever generated as someone else's padding halo (never eligible
to mesh), the parent stays masked with a permanent hole and nothing to ever fill it. Since
`level_ratio` (4) is now ≤ `cells_per_chunk_axis` (32) for every adjacent level pair, one parent
cell's footprint always lands inside exactly one child chunk (simpler than the old macro/detail
case, where a 128-vs-32 ratio meant one macro cell could span several detail chunks). Physics
collision (leaf-level only; every coarser level's job never builds one) shares this exact face-walk
(`build_terrain_collision_geometry`) and is built in the same background job as the render mesh,
then installed via `physics_world`'s prepare/create/replace-static-triangle-mesh-collision lifecycle
described under Physics.

**Streaming** (`terrain_world`) splits cleanly along the same renderer-free/render-rate boundary
Multiplayer already establishes: `update_streaming` (called from `gameplay_tick`) walks every level
coarsest-first, computes a sphere-filtered desired chunk set around a focus point (the camera today)
at that level's own radius (+1, see above), and submits background generation jobs to the shared
`thread_pool` up to a per-tick budget — no renderer touched, so this stays valid for a future
headless server. `pump_ready_chunks` (called from `render_tick`, since it needs the
renderer/scene) submits mesh-build jobs and uploads/registers finished results. `pump_ready_colliders` (called from `gameplay_tick` — `physics_world` access is
gameplay-tick-rate only, see `### physics_world ownership`) installs, replaces, or destroys
colliders. A chunk leaving its streaming radius is only actually removed once *both* its render
half and collider half are torn down — whichever of those two different-rate functions gets there
second performs the removal, so eviction is correct regardless of ordering across a frame boundary.
Only the coarsest level is never evicted (each chunk is huge and cheap; revisit only if a long
session's memory footprint ever actually becomes a problem) — every other level, including the
leaf, streams in and out by its own configured radius.

**Editing** is one unified log per coarsest-level chunk, always at leaf resolution regardless of
which level an edit was made at or which chunks are currently resident —
`set_cell`/`set_cells_sphere`/`set_cells_box` append to the owning coarsest-level chunk's log
(creating it, still ungenerated, purely to hold the log if needed) and reapply immediately to any
resident chunk the edit overlaps. A `durable_override` aggregate lets that chunk's own mesh reflect
edits at its own resolution without ever needing leaf data resident. Regeneration is a pure
function of (seed, edit log): the same log replayed onto two independently-generated grids produces
byte-identical cells — verified directly in `tests/terrain_tests.cpp` — which is what lets a ship or
structure rest against edited terrain without desyncing across an eviction/regeneration cycle or a
reload.

**Persistence**: one append-only edit-log file per coarsest-level chunk under
`<save>/terrain/macro/`, plus `<save>/terrain/world.meta` (seed, layout, build tag). See "Terrain
save compatibility" under Process Arguments for the no-backward-compatibility policy — a save whose
build tag doesn't match the current build is refused outright, never migrated (this changed, and
therefore auto-invalidated every pre-existing save, when the layout format moved from a single
macro/detail split to the general `level_count`/`level_ratio`/`leaf_cell_size` shape above).

**Spawn point**: the camera's initial position (`initialize_client_state`, `client_state.cpp`) is
found by raymarching outward from the guaranteed origin hub along a fixed direction — coarse steps
to bracket the outermost air/solid transition, then a few bisection steps to refine it — rather than
assuming a fixed radius offset from `junction_hub_radius`. The topology pyramid can displace the
nominal hub surface by more than 2 km once the coarsest levels are included, and a cylinder
happening to launch along that exact direction can push it out further still, so a fixed offset
could land the camera embedded in solid rock or floating in open space depending on seed/direction;
the raymarch uses pure topology depth (no fbm cave carving) since caves are small near-surface
pockets that would make "where is the general ground level" unstable to bracket.

Not built: greedy meshing, visual smoothing at LOD seams (currently a hard swap between adjacent
levels, not a blend), any cross-instance physics synchronization (see `### physics_world
ownership`), and any renderer-side impostor/LOD tier beyond the coarsest level's own streaming
radius — a cylinder longer than that is simply not visible beyond it yet. The cylinder graph's edge
rule is a bounded local approximation (a fixed distance cap plus one hash roll, not a true global
k-nearest-neighbor computation): deterministic and symmetric, but a purely content/density tuning
knob (`cylinder_edge_probability`), not an architectural constraint. The parent→child depth-field
cascade is clamped, not haloed, at a parent chunk's own boundary (see above) — a deliberate,
bounded approximation, not exact trilinear interpolation across every chunk boundary in the world.

### Gravity and Temperature

**Not planned in the near term.** `physics_world` applies zero gravity and exposes no gravity API —
no uniform vector, no position-dependent field. What follows records the intended design so it
isn't re-invented from scratch whenever this work resumes; it does not describe anything running
today.

Gravity would be a positive response to the density gradient averaged across medium-scale space.
With density defined to increase toward mass, the default relationship would be
`gravity_acceleration = coefficient * averaged_density_gradient`, with a positive coefficient;
another bounded response would be acceptable only if greater gradient magnitude stayed positively
correlated with greater acceleration magnitude — never negated or normalized to a direction, since
gravity here is not assumed to point along any fixed axis (a cylinder's radial pull, a hub's, or
any other region-local field).

The eventual terrain-field system would compute this medium-space averaged gradient at lower
resolution and lower frequency than visible terraforming, then publish immutable snapshots so every
gravity query during a physics step reads the same one. None of that — density field, gravity API,
or publish mechanism — exists yet.

Temperature is mutable state. For compute efficiency, it is updated at lower frequency and lower
resolution. Terminal ambient temperature is relative to average local density minus the larger
area's average local density, so high peaks should have lower terminal ambient temperature. An
imaginary heat source/sink pulls current temperature toward terminal ambient temperature.

### Characters

Kinematic controller, not a Jolt rigid body: each tick does its own sweep/shape-cast against nearby collision shapes (terrain mesh, ship structures, other characters) via `physics_world`, rather than being driven by Jolt's force integrator. Chosen for precise, responsive movement feel over physical realism.

Per tick, the character's local "up" is slerped (not snapped) toward `-normalize(gravity)` sampled at its position, so crossing a gravity-field boundary doesn't visibly snap the character's orientation. Movement input is expressed in the tangent-plane basis derived from that local up plus camera yaw, not world XZ.

A character is a `game_object` like any other, so standing on a moving ship and being parented to that ship's `game_object` for free-riding transform composition is a natural fit — how gravity should behave for a character *aboard* a ship (planetary field vs. the ship's own artificial-gravity convention, if any) is an open follow-on question this doc doesn't resolve.

### Ships

A ship/station's **structural connectivity** is a general graph (parts as nodes, joints as edges) that explicitly allows cycles — e.g. a ring station where segment N connects back to segment 0. This cannot be `game_object_registry`'s transform tree directly: that tree is single-parent and its `set_parent()` actively rejects cycles (by design, for unrelated reasons — see `engine/scene/game_object.hpp`). The two stay separate:

- Each part is still one `game_object` (transform/render) + one rigid body (physics), the existing per-object pattern.
- A new `ship_structure` graph tracks the real (possibly cyclic) connectivity, independent of any tree.
- For transform propagation only, one part is picked as the ship's root and the rest are attached to `game_object_registry` via a spanning tree derived from `ship_structure` (BFS/DFS from root) — satisfies the tree's single-parent constraint without pretending the ship itself is tree-shaped.
- Physically, each edge in `ship_structure` becomes a Jolt constraint between the two parts' rigid bodies (fixed/weld by default; hinge/slider for parts designed to move, e.g. turrets or doors) — constraints support arbitrary graphs including loops, unlike a single compound shape. Accepted tradeoff: many small linked rigid bodies cost more than one compound shape; not worth optimizing before it's measured to matter.
- Attachment is freeform, not grid-snapped: each part type defines its own socket positions/orientations in local space; two parts connect when compatible sockets align within tolerance.
- Disconnection (e.g. destroying a part) only splits a ship into two when removing that edge actually disconnects the graph — not merely because it was "the parent" in the derived spanning tree. This is graph connectivity, checked against `ship_structure`, not against the transform tree.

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
render-thread-only. A per-frame byte budget limits upload work per tick (one oversized request may
still exceed it, so it can't starve); a separate configurable backlog limit (256 MiB by default)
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

## Physics

### physics_world

Thin wrapper around a Jolt `JPH::PhysicsSystem`. Absolute positions are double precision; Jolt
operates in a nearby float coordinate frame relative to `physics_world::world_origin()` (Jolt is
built without `JPH_DOUBLE_PRECISION`). Rebasing that physics origin translates all Jolt bodies and
refreshes broadphase state while preserving their absolute positions. This simulation origin is
deliberately independent of every client's presentation-only render origin.

Rigid bodies are referenced by handles. Collision shapes passed to generic rigid-body creation are
Jolt's own ref-counted `JPH::Shape`; a created body takes its own reference, so the caller need not
outlive the bodies using it, though shapes are still normally shared across many bodies to avoid
rebuilding them.

Prepared static triangle-mesh collision is a separate owned lifecycle intended for streamed
terrain. `prepare_static_triangle_mesh_collision` copies chunk-local float vertices and 32-bit
triangle indices and builds the expensive Jolt mesh shape without touching a physics system, so a
worker may perform it. The prepared result retains its absolute double-precision placement and is
moved into a short physics-thread create/replace operation. The live handle owns the ref-counted
mesh shape and static body. Replacement builds the complete new collider before changing the live
one; invalid input leaves the old handle and collider intact. Create, replace, and destroy wake
dynamic bodies overlapping affected terrain bounds.

`physics_world` applies zero gravity and has no gravity API — no uniform vector, no
position-dependent field. See "Gravity and Temperature" under Gameplay World for the deferred
design; nothing there is implemented against this type yet.

A game object's render and physics representations are destroyed together, so gameplay code never has to manage a physics handle directly.

### physics_world ownership

`physics_world` is not part of canonical/replicated `game_state` — it is a locally-owned,
best-effort deterministic realization that each running process (a future headless server, each
client) constructs and ticks independently from the same canonical inputs (object transforms,
terrain edit log), never something shared or continuously replicated. `game_state::request_physics()`
constructs and initializes one on first call rather than a plain member existing unconditionally,
since not every `game_state` needs local physics (e.g. one used only for menu/preview rendering).
Cross-instance synchronization — an authority pushing a correction into a dependent instance's
physics — is real future work this ownership model must not preclude, but is not implemented now,
consistent with Multiplayer's wire-protocol/authority section above already being deferred.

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
Scoped CPU zones plus GPU zones timed via Vulkan timestamp queries. Not fail-safe: a lossy, fixed-size per-thread buffer that overwrites its oldest entry once full. Dumped on demand to a trace file viewable in a standard trace viewer.

### Log
Best-effort durable even under low-memory conditions: formats without heap allocation and flushes immediately, since a logging call must never itself become a new failure.
