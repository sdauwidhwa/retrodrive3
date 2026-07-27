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
A single fixed 64×64×64 float density volume (`engine/world/world_chunk.hpp`) — no multi-chunk streaming, no mesh extraction/rendering of it, no world-gen algorithm yet. A freshly created save fills it with a deterministic off-center sphere (see `world_chunk::fill_default`). Saved/loaded as a small versioned binary format (`engine/world/world_chunk_io.hpp`) at `save_dir/world/chunk_0_0_0.bin` — the coordinate-addressed filename previews a future multi-chunk layout without implementing one. Native-endianness raw float dump — fine for Linux/Windows x86_64, both little-endian.

### Three distinct "path" concepts (easy to conflate)
1. `--path-saved-game` — the folder holding multiple saves; only used as the implicit default location for the menu's New Game/Load Game buttons.
2. `--load-game path` — its own explicit save directory, for "skip the menu, load this."
3. `--create-saved-game path` — its own explicit save directory, for the one-shot "initialize a save and exit" utility invocation.


## Gameplay World

The game world is represented with grid density field.  
The game world is partitioned as constant sized chunks along axis.  
The game generate chunks in multiple steps, from lower to higher resolutions. For faster generation and loading, the world might be generated or loaded not to the hightest detail level.  

Gravity is not uniformly `-Y`. Gravity is a constant vector field correlated to terrain generation. Terrain change will affect it.  
Temperature is a state that could be changed. For compute efficiency temperature is updated at lower frequency and is of lower resolution.  
Terminal ambient temperature is relative to average local density minus larger area's average local density. Which means high peaks should have lower terminal ambient temperature. There is an imaginary heat source/sink that pulls current temperature towards terminal ambient temperature.  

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
