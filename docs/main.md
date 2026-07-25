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
A collection of objects. It stores objects of different types. Object in some pipeline could have compact representation therefore the objects are tracked by handles.

### rendered_view
class
A collection of intermediate resources required for avoiding conflict of concurrent rendering.
(In the future we will allow different views to have shared resources to save memory and they wait one another.)
It does not own the final render target so that we can stack different scenes on top of each other. For example, preview of inventory items.

### pipeline_primary
Deferred. Rendering split into 3 aspect. Meshing, shading and lighting.
GBuffer uses a pipeline and material id.

#### mesh_simple

#### shading_simple_pbr


### pipeline_simple
Simple forward pipeline.

## Physics

### physics_world
class
Thin wrapper around a Bullet3 `btDiscreteDynamicsWorld`. Rigid bodies are tracked by `handle_rigid_body` (index + generation), the same `compact_handle`/`compact_pool` idiom used for every other handle in the engine, so `game_object` can hold one directly alongside `render_primary`/`render_simple`. Collision shapes are not owned by `physics_world` — they're normally shared across many bodies (e.g. every spawned instance of the same kind of object sharing one shape), so the caller owns shape lifetime, the same way it already owns mesh/material upload lifetime for rendering.

`game_object_registry::destroy()` bridges to `physics_world` exactly like it already does to `render_scene`: a destroyed object's rigid body is detached and destroyed as part of the same call, so gameplay never has to know a `handle_rigid_body` exists. `game_object_registry::sync_physics_transforms()` is the physics-to-transform-tree counterpart of `sync_render_transforms()` — it runs before `tick()` and writes each physics-driven object's simulated position/rotation into `local_transform`, which `tick()` then composes into `world_transform` like any other object.



