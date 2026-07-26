# RetroDrive

Game targeting Linux and Windows, built natively on each system.

- vulkan 1.4
- GLFW
- GLM
- DXC (lib shipped with application)
- Bullet3
- web assembly engine
- web assembly peripheral for player building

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
