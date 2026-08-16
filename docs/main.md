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
`app_mode::in_game` — the fixed-timestep loop (`gameplay_tick`/`render_tick`, see `gameplay/game_state.hpp`) reached by choosing New Game from the menu.

### Headless
Not implemented yet. `--multiplayer-join`/`--headless-server` are recognized by the CLI parser (so they don't error as unknown options) — both log "not implemented yet" and exit before any window/renderer is created. Real networking is future work.

## Multiplayer

**Principle, not a protocol design.** `game_state` (`gameplay/game_state.hpp`) owns simulated
state but no live renderer, window, UI, filesystem path, or transport/session object. It should
remain free of networking transport types as those are introduced. `gameplay_tick(state,
fixed_dt)` is the fixed-cadence simulation entry point; client-local camera state and `render_tick`
remain presentation concerns.

This separation keeps a future headless server tractable: it can construct a `game_state` and drive
`gameplay_tick` without a window, renderer, camera, or DOM tree. `--headless-server` remains a stub
until that entry point is implemented.

Forward-looking, kept minimal for now: any future networked object needs an explicit **authority** — which peer's simulation is currently the source of truth for it — but that's data that lives alongside game state (e.g. per-`game_object` or per-subsystem), never a field baked into `game_state`'s own types. Wire protocol, snapshot/delta serialization, and prediction/reconciliation are all explicitly deferred — not designed here.

## Gameplay World

### World generation

No world-generation system is currently implemented.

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

The eventual world-field system would compute this medium-space averaged gradient at lower
resolution and lower frequency than visible terraforming, then publish immutable snapshots so every
gravity query during a physics step reads the same one. None of that — density field, gravity API,
or publish mechanism — exists yet.

Temperature is mutable state. For compute efficiency, it is updated at lower frequency and lower
resolution. Terminal ambient temperature is relative to average local density minus the larger
area's average local density, so high peaks should have lower terminal ambient temperature. An
imaginary heat source/sink pulls current temperature toward terminal ambient temperature.

### Characters

Kinematic controller, not a Jolt rigid body: each tick does its own sweep/shape-cast against nearby collision shapes (ship structures, other characters) via `physics_world`, rather than being driven by Jolt's force integrator. Chosen for precise, responsive movement feel over physical realism.

Per tick, the character's local "up" is slerped (not snapped) toward `-normalize(gravity)` sampled at its position, so crossing a gravity-field boundary doesn't visibly snap the character's orientation. Movement input is expressed in the tangent-plane basis derived from that local up plus camera yaw, not world XZ.

A character is a `game_object` like any other, so standing on a moving ship and being parented to that ship's `game_object` for free-riding transform composition is a natural fit — how gravity should behave for a character *aboard* a ship (planetary field vs. the ship's own artificial-gravity convention, if any) is an open follow-on question this doc doesn't resolve.

### Ships

A ship/station's **structural connectivity** is a general graph (parts as nodes, joints as edges) that explicitly allows cycles — e.g. a ring station where segment N connects back to segment 0. This cannot be `game_object_registry`'s transform tree directly: that tree is single-parent and its `set_parent()` actively rejects cycles (by design, for unrelated reasons — see `scene/game_object.hpp`). The two stay separate:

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

Prepared static triangle-mesh collision is a separate owned lifecycle intended for streamed static geometry. `prepare_static_triangle_mesh_collision` copies chunk-local float vertices and 32-bit
triangle indices and builds the expensive Jolt mesh shape without touching a physics system, so a
worker may perform it. The prepared result retains its absolute double-precision placement and is
moved into a short physics-thread create/replace operation. The live handle owns the ref-counted
mesh shape and static body. Replacement builds the complete new collider before changing the live
one; invalid input leaves the old handle and collider intact. Create, replace, and destroy wake
dynamic bodies overlapping the affected bounds.

`physics_world` applies zero gravity and has no gravity API — no uniform vector, no
position-dependent field. See "Gravity and Temperature" under Gameplay World for the deferred
design; nothing there is implemented against this type yet.

A game object's render and physics representations are destroyed together, so gameplay code never has to manage a physics handle directly.

### physics_world ownership

`physics_world` is not part of canonical/replicated `game_state` — it is a locally-owned,
best-effort deterministic realization that each running process (a future headless server, each
client) constructs and ticks independently from the same canonical inputs (object transforms), never something shared or continuously replicated. `game_state::request_physics()`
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
