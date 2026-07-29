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
### Global
--path-assets     path  
--path-shaders    path  
--path-logs       path  
--path-config     path  
--path-saved-game path — a folder that can hold *multiple* saved games (each its own subdirectory), not a save itself. There's no save-management UI yet to list/pick among them; see "Game State and Saves" below.

### Launch game and enter main menu
No arg needed  

### Launch game and load save
--load-game path — an explicit save directory, independent of --path-saved-game.

### Create (initialize) saved game
--create-saved-game path — an explicit save directory, independent of --path-saved-game and --load-game. Writes a fresh day-1 world chunk and exits; does not start playing.  
Options to be designed  

### Launch game and join server
--multiplayer-join ip:port  

### Launch headless server
--headless-server port save_game_path  



## Application flow
### Menu
`app_mode::main_menu` — a real DOM tree (New Game / Load Game / Multiplayer / Quit), laid out and interacted with every render frame like any other DOM content, but with no gameplay tick running underneath it. New Game and Load Game both act on a single default save slot under `--path-saved-game` (there's no save-slot naming/browsing UI yet — building one needs a text-input DOM widget that doesn't exist), differing only in whether `create_saved_game` runs first. Clicking either transitions into `in_game` in-process (no restart): a `game_state` is constructed and populated, then the loop switches which `dom_tree` and code path it runs, resetting the fixed-timestep accumulator so the transition itself doesn't cause a burst of catch-up ticks. Multiplayer logs "not implemented yet" and stays on the menu. Quit calls `rendered_window::request_close()`.

### In game
`app_mode::in_game` — the fixed-timestep loop (`gameplay_tick`/`render_tick`, see `engine/gameplay/game_state.hpp`) reached either by choosing New Game/Load Game from the menu, or directly via `--load-game`. Simulation itself is unchanged: the cylinder-rain stress test still runs, now alongside an explicit `game_state` that also holds the day-1 `world_chunk`.

### Headless
Not implemented yet. `--multiplayer-join`/`--headless-server` are recognized by the CLI parser (so they don't error as unknown options) — both log "not implemented yet" and exit before any window/renderer is created. Real networking is future work.

## Game State and Saves

**On-disk save is not part of game state.** Loading authoritatively overwrites game state (never merges into it) when loading a world partition/chunk — there is no persistent "save file" object mirrored live in memory. Disk is a one-shot I/O format: read once into the authoritative in-memory `game_state`, or written out from it on demand. See `engine/gameplay/game_state.hpp`'s `create_new_game`/`load_game` — the only place `game_state` is ever touched by a path at all.

### world_chunk (day 1)
A single fixed 64×64×64-sample density volume (`engine/world/world_chunk.hpp`, see the Terrain section below for the LOD/material model this now supports). `state.world` specifically — the one `create_new_game`/`load_game` populate — is a save/load round-trip concern only: it's never meshed or rendered itself, and is independent of the separately-generated, tiled terrain grid (`game_state::terrain_slots`) that actually renders. A freshly created save fills it via `world_chunk::generate()` (`engine/world/world_gen.hpp`'s seeded noise functions). Saved/loaded as a small versioned binary format (`engine/world/world_chunk_io.hpp`) at `save_dir/world/chunk_0_0_0.bin` — the coordinate-addressed filename previews a future multi-chunk layout without implementing one for `state.world` itself. Native-endianness raw dump — fine for Linux/Windows x86_64, both little-endian.

### Three distinct "path" concepts (easy to conflate)
1. `--path-saved-game` — the folder holding multiple saves; only used as the implicit default location for the menu's New Game/Load Game buttons.
2. `--load-game path` — its own explicit save directory, for "skip the menu, load this."
3. `--create-saved-game path` — its own explicit save directory, for the one-shot "initialize a save and exit" utility invocation.

## Multiplayer

**Principle, not a protocol design.** `game_state` (`engine/gameplay/game_state.hpp`) already has zero dependency on rendering, windowing, or UI — this section formalizes that it must *also* stay free of any networking/transport types (sockets, peer identity, session state) as those get introduced, the same way it already has zero knowledge of paths/files (see "Game State and Saves" above). `gameplay_tick(state, scene, fixed_dt)` remains the single fixed-cadence simulation entry point; `render_tick` and everything under presentation stay strictly optional consumers of `state` after the fact.

This is what makes a headless server tractable later: it constructs a `game_state` (plus a `render_scene`, which is GPU-free CPU pools, not a live renderer) and drives `gameplay_tick` on a fixed cadence with no window, no renderer, no DOM tree ever created. `--headless-server` stays a stub until that entry point is actually written — not designed here.

Forward-looking, kept minimal for now: any future networked object needs an explicit **authority** — which peer's simulation is currently the source of truth for it — but that's data that lives alongside game state (e.g. per-`game_object` or per-subsystem), never a field baked into `game_state`'s own types. Wire protocol, snapshot/delta serialization, and prediction/reconciliation are all explicitly deferred — not designed here.

## Gameplay World

### Terrain

The game world is represented with grid density field.  
The game world is partitioned as constant sized chunks along axis.  
The game generate chunks in multiple steps, from lower to higher resolutions. For faster generation and loading, the world might be generated or loaded not to the hightest detail level.  

Mesh extraction uses Dual Contouring (Surface Nets as the simpler fallback if DC's QEF solving proves not worth its complexity) rather than Marching Cubes — preserves sharp edges/corners, which matters once player-built structures and carved tunnels sit inside terrain. Requires a normal/gradient estimate per density sample (finite-difference on the density field, not stored Hermite data — avoids doubling per-voxel storage) to place each cell's vertex.

Each chunk has exactly 3 LOD levels — L0 full (64³), L1 mid (32³), L2 coarse (16³), each half the previous's resolution — rather than an open-ended mip-chain. LOD here isn't just a loading-speed trick: distant chunks stay at a *permanently* reduced level for rendering/physics cost, not only transiently while streaming in, which is why a 3rd level earns its keep over 2 (2 would only make sense for the pure loading-transient case). LOD residency is a whole-chunk property — a chunk is entirely at one of the 3 levels at a time, never partially L0/partially L2 internally, so every seam problem stays at chunk-to-chunk boundaries (see below) rather than adding a second, intra-chunk case. Dual Contouring runs independently per level to produce that LOD's mesh. Known open problem, not solved here: seams where adjacent chunks resident at different levels meet (the standard voxel-LOD "crack" problem) — revisit with transition cells/skirts when it's actually visible, not before. Also not solved here: what actually triggers a chunk's LOD to change (distance thresholds, hysteresis) and the runtime mechanics of regenerating/re-meshing/re-uploading it when it does — that leans on the async asset streaming this engine doesn't have yet (`render_asset_state`/`async_upload_ticket` only ever reach `ready` via a blocking upload today).

Each level is independently *generated*, not downsampled, by default — the load-bearing choice for the "permanent distant LOD" goal above: a chunk that will only ever be viewed at L2 must never pay to generate L0/L1 at all, it evaluates the world-gen noise function directly at 16³ samples. Downsampling (deriving a coarser level from an already-resident finer one) is a cheap secondary path for when a finer level happens to already be resident, not the primary mechanism. This generalizes "the world might be generated or loaded not to the highest detail level" from "one deferred level" to "any of the 3, chosen independently."

Persistence: any chunk ever generated or loaded is written to disk in full (matching day-1's `chunk_0_0_0.bin` behavior), not just terraformed ones. Simpler than tracking edited-vs-pristine and regenerating pristine chunks from seed on demand; revisit only if save-file size actually becomes a problem.

Procedural generation is a seeded, multi-octave 3D noise field (domain-warped), evaluated directly as density at each sample — not a heightmap. A heightmap can't represent overhangs, caves, or the loop-shaped structures the Ships section below needs to embed into terrain; a true 3D scalar field can.

Material (stone, sand, dirt, ore, ...) is a per-voxel ID parallel to density, at every resident level — a small integer, generated alongside density by the same per-point world-gen rule, categorical rather than blended the way density is. Each level's material array matches that level's own resolution, generated (or, on the downsampling path, derived by majority vote) alongside that level's density. A Surface Nets vertex takes its material from a majority vote among its cell's *solid* corners — never interpolated, since material doesn't blend the way a crossing point does. First-pass rendering: material drives per-vertex color tint via `cpu_mesh`'s existing `color` channel (defined on `cpu_mesh_vert` already, just not touched by the terrain mesh yet) — cheapest way to make materials visually distinguishable before investing in real per-material PBR textures/sub-meshes, which needs the categorical data validated first.

Explicitly not designed here: terraforming vs. LOD interaction. Once a region is edited, its data has diverged from what pure procedural generation would reproduce, so a coarser level for an edited region can no longer just be regenerated from noise — every resident level would need the edit applied consistently. Real, unresolved problem, called out rather than glossed over, same treatment as the cross-chunk seam problem above.

### Gravity and Temperature

Gravity direction at a point is the negative of the density field's gradient there (points from empty space toward mass) — computed from the same field Terrain samples above, not a separate simulation. Like temperature below, gravity is resolved on a lower-resolution, lower-frequency-updated grid derived from density, not recomputed at full resolution on every terraforming edit.  
Temperature is a state that could be changed. For compute efficiency temperature is updated at lower frequency and is of lower resolution.  
Terminal ambient temperature is relative to average local density minus larger area's average local density. Which means high peaks should have lower terminal ambient temperature. There is an imaginary heat source/sink that pulls current temperature towards terminal ambient temperature.  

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
Use bindless texture. Sampler baked into SRV.

### Shader compilation
Use HLSL, compile to SPIR-V in runtime. Ship the DXC library with the application.

### rendered_window
A package of a window and a swapchain.

### rendered_scene
class
A collection of objects. It stores objects of different types. Object in some pipeline could have compact representation on GPU side therefore the objects are tracked by handles.

### rendered_view
A collection of intermediate resources required for avoiding conflict of concurrent rendering. Does not own the final render target, so scenes can be stacked on top of each other (e.g. an inventory item preview). Future: views may share resources to save memory, at the cost of waiting on each other.
It does not own the final render target so that we can stack different scenes on top of each other. For example, preview of inventory items.

### pipeline_primary
Deferred. Rendering split into 3 aspect. Meshing, shading and lighting.
GBuffer contains a pipeline and material id.

#### mesh_simple

#### shading_simple_pbr


### pipeline_simple
Simple forward pipeline.

## Physics

### physics_world
Thin wrapper around a Bullet3 `btDiscreteDynamicsWorld`. Rigid bodies are referenced by handle, the same idiom as every other handle in the engine. Collision shapes are not owned by `physics_world` — they're normally shared across many bodies, so the caller owns shape lifetime.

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
