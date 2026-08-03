# RetroDrive

Game targeting Linux and Windows, built natively on each system.

- vulkan 1.4
- GLFW
- GLM
- DXC (lib shipped with application)
- Bullet3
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

The option currently enters the in-game loop, but `load_game` is a no-op persistence stub and does
not read the path yet.

### Create (initialize) saved game

```
--create-saved-game <path>
```

Currently logs that creation is a no-op and exits before creating a window or renderer.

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

## Game State and Saves

The intended game world will be partitioned and LOD-streamed in support of Astroneer-style
terraforming, but no new terrain representation or persistence format has been selected yet. See
`engine/gameplay/game_state.hpp`'s `create_new_game`/`load_game`: both are currently no-op stubs,
kept as integration boundaries so a future save system can be introduced without restructuring
the application flow.

### Three distinct "path" concepts (easy to conflate)

1. `--path-saved-game` — the future folder holding multiple saves; currently supplies the menu's
   placeholder New Game/Load Game location.
2. `--load-game path` — an explicit future save directory; currently skips the menu and enters the
   game without reading it.
3. `--create-saved-game path` — an explicit future save directory; currently logs a no-op and
   exits.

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

Removed — the previous grid-density-field/chunked-LOD/Surface-Nets terrain system has been torn out,
pending a fresh design. `engine/world/` no longer exists. Nothing currently defines terrain sample
layout, chunk dimensions, edit encoding, extraction algorithm, seam policy, LOD policy, streaming
state, or persistence. The following implemented contracts are prerequisites, not a terrain
representation:

- Absolute positions and root object anchors use double precision. Object/chunk-local transforms
  and vertex positions remain small floats.
- Each client owns a snapped presentation-only render origin. Camera and object positions are
  converted to render-local floats only after subtracting that origin. A shared simulation never
  takes its origin from a camera; Bullet owns a separate physics origin.
- Primary meshes receive local axis-aligned bounds when uploaded. Bounds are transformed into the
  current render space and culled against the view's six Vulkan/reverse-Z frustum planes. Bounds
  describe visibility only and do not determine terrain residency.
- CPU mesh arrays may be prepared off-thread, then moved into the renderer's thread-safe
  priority/FIFO producer queue. Vulkan work remains on the render thread. A per-frame byte budget
  limits upload work; one oversized request may exceed the budget so it cannot starve. A separate
  configurable backlog limit (256 MiB by default) rejects new work with an invalid ticket before
  queued CPU storage can grow without bound.
- Upload tickets expose queued/uploading/ready/failed state and support cancellation. Replaced mesh
  buffers stop being recorded immediately and are retired only after submission fences prove that
  prior GPU use has completed.
- The primary terrain-capable vertex layout packs tint as normalized RGBA8 and carries a 16-bit
  renderer material slot. `0xffff` selects the object's fallback material. A triangle's three
  categorical slots must agree, so extraction duplicates vertices at material boundaries.
- A renderer material slot is transient runtime state, never a saved terrain material identity.
  The terrain system must resolve persistent material IDs to resident renderer materials before
  mesh upload and keep every referenced material resident for the mesh's lifetime. Merely having a
  slot number in range is not proof that its descriptor is populated.

#### Human validation gate for the first terrain producer

The non-visual contracts have automated tests, but the first extracted terrain should not be
accepted without a human runtime pass:

1. Place the same deterministic chunk layout near world zero and near `1e12` units. Move slowly
   across render-origin cell midpoints (with the default 1024-unit cells, around `n*1024 + 512`).
   Geometry, lighting, and camera motion must not pop, swim, or jitter.
2. Hold residency fixed and move chunks across all six camera planes. They should disappear only
   after their bounds leave the view; culling must not unload, regenerate, or cancel them.
3. Render adjacent triangles with different material slots, plus mirrored and non-uniformly scaled
   test meshes. Material boundaries must remain categorical, and normal-map lighting must not flip
   or skew.
4. Rapidly replace and cancel chunk revisions while exceeding both the per-frame upload budget and
   the backlog limit. Input must stay responsive; rejected work must return an invalid ticket; no
   Vulkan validation error or stale mesh may appear.
5. Let sleeping bodies rest on a chunk, then remove/replace its collider and rebase the physics
   origin. Affected bodies must wake and resolve/fall while absolute positions remain continuous.
6. Display numeric gravity samples or debug arrows and compare them with the published averaged
   density gradient. With the linear adapter, doubling gradient magnitude at equal direction must
   double acceleration, independent of rigid-body mass.

### Gravity and Temperature

Gravity is a positive response to the density gradient averaged across medium-scale space. With
density defined to increase toward mass, the default relationship is
`gravity_acceleration = coefficient * averaged_density_gradient`, with a positive coefficient;
another bounded response is acceptable only if greater gradient magnitude remains positively
correlated with greater acceleration magnitude. The vector must not be negated or normalized.

The caller-supplied gravity sample is an acceleration vector in world-units per second squared, so
its magnitude and sign pass through to physics rather than being reduced to a direction. The
coefficient converts the chosen density units per world-unit into world-units per second squared.
`physics_world` accepts a position-dependent sampler in absolute double-precision coordinates; it
does not derive, average, or normalize density itself.

The eventual terrain-field system should compute the medium-space averaged gradient at lower
resolution and lower frequency than visible terraforming. It should publish immutable field
snapshots at a simulation boundary, then let every gravity query during a physics step read the
same snapshot. Rebuilding or swapping a snapshot is the caller's job; no density field exists yet.

Temperature is mutable state. For compute efficiency, it is updated at lower frequency and lower
resolution. Terminal ambient temperature is relative to average local density minus the larger
area's average local density, so high peaks should have lower terminal ambient temperature. An
imaginary heat source/sink pulls current temperature toward terminal ambient temperature.

### Characters

Kinematic controller, not a Bullet3 rigid body: each tick does its own sweep/shape-cast against nearby collision shapes (terrain mesh, ship structures, other characters) via `physics_world`, rather than being driven by Bullet3's force integrator. Chosen for precise, responsive movement feel over physical realism.

Per tick, the character's local "up" is slerped (not snapped) toward `-normalize(gravity)` sampled at its position, so crossing a gravity-field boundary doesn't visibly snap the character's orientation. Movement input is expressed in the tangent-plane basis derived from that local up plus camera yaw, not world XZ.

A character is a `game_object` like any other, so standing on a moving ship and being parented to that ship's `game_object` for free-riding transform composition is a natural fit — how gravity should behave for a character *aboard* a ship (planetary field vs. the ship's own artificial-gravity convention, if any) is an open follow-on question this doc doesn't resolve.

### Ships

A ship/station's **structural connectivity** is a general graph (parts as nodes, joints as edges) that explicitly allows cycles — e.g. a ring station where segment N connects back to segment 0. This cannot be `game_object_registry`'s transform tree directly: that tree is single-parent and its `set_parent()` actively rejects cycles (by design, for unrelated reasons — see `engine/scene/game_object.hpp`). The two stay separate:

- Each part is still one `game_object` (transform/render) + one rigid body (physics), the existing per-object pattern.
- A new `ship_structure` graph tracks the real (possibly cyclic) connectivity, independent of any tree.
- For transform propagation only, one part is picked as the ship's root and the rest are attached to `game_object_registry` via a spanning tree derived from `ship_structure` (BFS/DFS from root) — satisfies the tree's single-parent constraint without pretending the ship itself is tree-shaped.
- Physically, each edge in `ship_structure` becomes a Bullet3 constraint between the two parts' rigid bodies (fixed/weld by default; hinge/slider for parts designed to move, e.g. turrets or doors) — constraints support arbitrary graphs including loops, unlike a single compound shape. Accepted tradeoff: many small linked rigid bodies cost more than one compound shape; not worth optimizing before it's measured to matter.
- Attachment is freeform, not grid-snapped: each part type defines its own socket positions/orientations in local space; two parts connect when compatible sockets align within tolerance.
- Disconnection (e.g. destroying a part) only splits a ship into two when removing that edge actually disconnects the graph — not merely because it was "the parent" in the derived spanning tree. This is graph connectivity, checked against `ship_structure`, not against the transform tree.

## Rendering

The primary deferred pipeline uses bindless material texture arrays with a shared sampler. Renderer
handles and descriptor-array indices are process-local residency state, not persistent asset IDs.

### Shader compilation
Use HLSL, compile to SPIR-V in runtime. Ship the DXC library with the application.

### rendered_window
A package of a window and a swapchain.

### rendered_scene

A GPU-free collection of CPU render-object records, separated by pipeline and referenced through
generation-checked handles. The scene stores high-precision object anchors but has no single origin:
each submission supplies its own `render_origin_world`, `render_to_clip`, and camera position in
that render-local frame, so multiple views can render one scene from different nearby origins.

### rendered_view

A collection of intermediate resources required to avoid conflicts between concurrent rendering.
It does not own the final render target, allowing scenes to be stacked, such as an inventory item
preview over the main view. Future views may share resources to save memory at the cost of waiting
on one another.

### pipeline_primary

Deferred rendering split into meshing, shading, and lighting. The G-buffer stores the shading kind
and material slot plus interpolated surface attributes. Mesh-local AABBs are transformed and
frustum-culled per view before drawing. Streamed mesh upload and fence-safe retirement follow the
contracts listed under Terrain.

#### mesh_simple

Positions, normals, tangents, and texture coordinates remain float. Vertex tint is packed RGBA8;
the categorical 16-bit material slot is flat across a triangle, with `0xffff` selecting the
rendered object's fallback material.

#### shading_simple_pbr


### pipeline_simple
Simple forward pipeline.

## Physics

### physics_world

Thin wrapper around a Bullet3 `btDiscreteDynamicsWorld`. Absolute positions are double precision;
Bullet operates in a nearby float coordinate frame relative to `physics_world::world_origin()`.
Rebasing that physics origin translates all Bullet objects and refreshes broadphase/contact state
while preserving their absolute positions. This simulation origin is deliberately independent of
every client's presentation-only render origin.

Rigid bodies are referenced by handles. Collision shapes passed to generic rigid-body creation are
not owned by `physics_world`; the caller must keep a shared shape alive for every body that uses it.

Prepared static triangle-mesh collision is a separate owned lifecycle intended for streamed
terrain. `prepare_static_triangle_mesh_collision` copies chunk-local float vertices and 32-bit
triangle indices and builds the expensive Bullet BVH without touching a dynamics world, so a
worker may perform it. The prepared result retains its absolute double-precision placement and is
moved into a short physics-thread create/replace operation. The live handle owns the copied arrays,
Bullet mesh interface, BVH shape, and static body. Replacement builds the complete new collider
before changing the live one; invalid input leaves the old handle and collider intact. Create,
replace, and destroy wake dynamic bodies overlapping affected terrain bounds.

Position-dependent gravity is supplied as an acceleration-field callback sampled at absolute
double-precision positions. Active dynamic bodies receive the sampled vector, including magnitude,
on each physics step without being artificially kept awake. Publishing or explicitly refreshing a
new field snapshot validates all body samples before changing the live field, then wakes sleeping
bodies only where acceleration changed. The callback should capture/read the immutable
medium-space field snapshot described under Gravity rather than query mutable terrain data during
a step. Sampling is currently at each body's center of mass; extended-body/tidal integration is a
future layer, not implied by this point-field hook.

A game object's render and physics representations are destroyed together, so gameplay code never has to manage a physics handle directly.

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
