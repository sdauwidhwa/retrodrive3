# Styles

These are preferred conventions for project-owned code, not a claim that every existing file conforms. Existing code mixes some naming styles: networking predicates such as `ready()`, `closed()` and `connected()` lack the `wz_` prefix, and third-party interface overrides follow their libraries.

## Symbols
snake case for member variable, member methods, local variables  
Global objects have `g_` prefix.  
Member variable of non POD types has prefix `m_`.  
Pointers has extra prefix of "p_".  
Arrays add `v_` to prefix.  
```
int     m_count;
Item*   m_p_items;
char*   p_str;
int**   pp_counter;
pvp_users // a pointer to array of pointers to users.  
ppv_users // a pointer to pointer of array of consecutive user objects.  
```



Compound names are semantic big-endian: the family first, then refinements.
```
tick_game, tick_game_glide, group_sim_physics, pipeline_primary, shading_simple_pbr
```

Each area gets its own namespace, so names inside it drop the area prefix (`graphics::asset_manager`, not `graphics_asset_manager`). Graphics code is in `graphics`; other areas move as they are touched.

c++ functions uses auto and return type declared on the right  
```
auto method(int a) -> int;  
```

for methods that returns and variables that represents a bool, add prefix wz (for whether)  
```
auto wz_empty() const -> bool; // report whether it is empty
auto clear() -> void;         // mutate it; no predicate prefix
```

## Implementation placement
The current codebase puts substantive terrain generation, meshing, networking, task scheduling, diagnostics, and application implementations in `.cpp` files. Headers contain declarations, templates, and inline wrappers/helpers. Some large wrappers, including physics and rendering, remain implemented in headers; this guide does not imply they have been moved.

Prefer keeping heavyweight third-party implementation details behind `.cpp` boundaries where practical. The current PCH still includes Jolt and platform headers, plus Vulkan/GLFW in client builds. Reducing that exposure is a separate design change.

## Aggregate struct initialization
Use designated initializer syntax on aggregate structs, especially Vulkan create info structures.


## Deterministic simulation code
Outside `target-client`, call `deterministic_math` instead of `<cmath>`'s and glm's trigonometry, exponentials and logarithms, and put calls whose order matters, such as random draws, in separate statements ([simulation.md](simulation.md#deterministic-math)).


## Avoid method used only once
When need to describe a block of code, use comment and braces.


## Aggressive nesting
When a type is mostly used as a member of another type, nest it.


## Vulkan CreateInfo named as desc
Variables of vulkan create info prefer names of `desc` or similar like `desc_texture`.  
A convention borrowed from D3D.

## goto is allowed
And preferred over adding a method used only once. Equally preferred versus lambda.  
However, 2 goto statements are not allowed to intersect. One wrapping another is still allowed.  
