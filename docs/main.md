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


## Shader compilation
Use HLSL, compile to SPIR-V in runtime. Ship the DXC library with the application.  


