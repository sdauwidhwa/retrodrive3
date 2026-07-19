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


Gravity is not uniformly `-Y`. Gravity is a constant vector field correlated to terrain generation. Terrain change will affect it.


## Rendering

### Shader compilation
Use HLSL, compile to SPIR-V in runtime. Ship the DXC library with the application.  

### rendered_window
A package of a window and a swapchain.



### rendered_scene
class
A collection of objects. It stored different kinds of objects.

### rendered_view
class
A collection of intermediate resources required for avoiding conflict of concurrent rendering.
(In the future we will allow different views to have shared resources to save memory and they wait one another.)
It does not own the final render target so that we can stack different scenes on top of each other. For example, floating background less picture in picture display of .



