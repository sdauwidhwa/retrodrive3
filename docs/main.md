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

Terrain itself (sample layout, chunking/streaming, extraction algorithm, LOD, persistence) is not
designed or implemented — a prior grid-density-field/chunked-LOD/Surface-Nets attempt was torn out
in full (`engine/world/` no longer exists). The rendering/physics infrastructure it would have
depended on (large-world coordinates, frustum culling, streamed mesh upload, per-triangle
categorical materials, position-dependent gravity) does exist — see Rendering and Physics below —
and is general-purpose, not specific to terrain.

### Gravity and Temperature

Gravity is a positive response to the density gradient averaged across medium-scale space. With
density defined to increase toward mass, the default relationship is
`gravity_acceleration = coefficient * averaged_density_gradient`, with a positive coefficient;
another bounded response is acceptable only if greater gradient magnitude remains positively
correlated with greater acceleration magnitude.

The caller-supplied gravity sample is an acceleration vector in world-units per second squared, so
its magnitude and sign pass through to physics rather than being reduced to a direction. The
coefficient converts the chosen density units per world-unit into world-units per second squared.
`physics_world` accepts a position-dependent sampler in absolute double-precision coordinates; it
does not derive, average, or normalize density itself — see `physics_world`'s gravity-field hook
under Physics, which already implements the snapshot-publish contract this section describes.

The eventual terrain-field system should compute the medium-space averaged gradient at lower
resolution and lower frequency than visible terraforming, then publish it through that hook. No
density field exists yet to do so.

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
