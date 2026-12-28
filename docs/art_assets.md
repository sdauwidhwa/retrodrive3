# Art assets

How models, textures and animation get into the game. This is a plan; almost none of it exists yet.

## Where the renderer stands

- Deferred PBR: a g-buffer pass, a resolve pass and shadows (`src/target-client/graphics/pipeline_primary`).
- Static meshes only. A vertex is position, normal, tangent, texcoord, tint and a material slot. The vertex shader takes one object transform per draw as a push constant.
- `graphics/cpu/gltf.cpp` reads glTF through cgltf: triangles, metallic-roughness materials and image paths, with each mesh node baked to its world transform. Deposits are its only users: `assets/deposits` holds models written by `scripts/generate_deposit_assets.py` (see [natural_resources.md](natural_resources.md)), staged beside the executables by CMake. Every part, crate and the humanoid is built in code from convex pieces.
- There is no skinning, morph target, animation sampling or compressed texture support.
- Rigid-piece puppets work: each piece is a render object posed from its parent's matrix in code (the humanoid's arms turn at the shoulders).

## Format: glTF 2.0

Everything that enters the repository as art is glTF 2.0, as `.glb` or `.gltf` with `.bin` and images. Every tool below can export it, it carries PBR materials, skins and animation, and cgltf already reads it.

- **Validation.** Every file runs through the Khronos glTF-Validator before it is accepted. Zero errors is the rule; warnings are reviewed.
- **Packing.** gltfpack (meshoptimizer) quantizes vertices, compresses with `EXT_meshopt_compression` and converts textures to KTX2/Basis Universal (`-tc`). Use the native build; the node build has no Basis support. Packing is a build step on the validated source file, so source assets stay editable.
- **Units and axes.** Metres, +Y up, as glTF specifies and as the game uses. A part's origin is its mount, or its centre if it has none.
- **Draco** is not used. meshopt decodes faster and gltfpack writes it.

## Authoring: Blender as the hub

Blender is the place where human work, scripted work and AI output meet, because it has all three of the following.

- **Non-destructive editing.** Modifier stacks (mirror, array, bevel, boolean, subdivision) and geometry nodes keep a model as a recipe and not a fixed set of triangles. An envelope or a propeller blade can stay a few curves and parameters.
- **Scripting.** The Python API builds geometry from math: airfoil sections lofted along a span with twist and taper, envelopes from a radius profile, ribs and rivets repeated along a hull. The same scripts run headless (`blender --background --python make_blade.py`) in a build step and export with `bpy.ops.export_scene.gltf`.
- **MCP.** The Blender Foundation released an official MCP server through Blender Lab on March 31, 2026, and community servers exist as well. An agent can drive a live Blender session: create objects, run scripts, inspect the scene, export.

Limits that shape the pipeline:

- Geometry-node results must be realized to a mesh before export. Instance export is experimental, and animation driven by geometry nodes does not survive.
- Animation leaves Blender as armature actions, so creatures are rigged with bones, not deformed by nodes.
- Blender cannot import meshopt-compressed files, so packed outputs never go back into Blender; the unpacked source does.

## Who makes assets

- **Code.** What we do now: convex pieces built in C++ (`structure.cpp`, `vessel_presentation.cpp`). The collision shape and the render mesh are the same pieces. This stays the source of truth for part collision, and art meshes are dressing on top.
- **Scripts in Blender.** Repeated structures and aerodynamic surfaces. Parametric, reviewable in diff form, and can be regenerated when a dimension changes.
- **Human artists.** Hero models, characters, creatures, materials. They deliver `.blend` sources plus validated glTF.
- **AI generators.** Fine for props, rocks, clutter and first drafts of creatures. They are poor at exact dimensions, clean topology and parts that must fit a mount, so their output gets retopology and cleanup in Blender before it enters the game.

| Generator | Notes |
|---|---|
| Tripo | Text and image to model; auto-rigging with several skeleton types (biped, quadruped, hexapod, avian, serpentine and more); GLB/FBX export. |
| Meshy | Text and image to model; high resolution textures; rigging for humanoids and quadrupeds; GLB export. |
| Rodin (Hyper3D) | Strong detail; no rigging. |
| Hunyuan3D | Open weights for the 2.x line, self-hostable on a consumer GPU; the 3.x line is hosted. |
| TRELLIS.2 | MIT licence, GLB output, self-hostable. |

Check each generator's licence terms for commercial use before shipping its output.

## Rigging

- **Humanoids.** Mixamo only rigs bipeds and is no longer the default choice. AccuRIG (free, Windows, GLB in and out) and Tripo or Meshy auto-rigging cover humanoids.
- **Creatures.** Tripo's skeleton types, Auto-Rig Pro inside Blender (quadrupeds and custom rigs, glTF export), Cascadeur for rig and animation, or open-source UniRig for skeleton prediction.
- **Rule.** One skeleton per creature family, with fixed bone names, so animations can be shared within a family. Each skin has at most 4 influences per vertex (`JOINTS_0`/`WEIGHTS_0`).

## What the engine needs for skinned meshes

1. A skinned vertex format: the current vertex plus `uint8x4` joints and `unorm8x4` or `float4` weights. It needs its own g-buffer and shadow vertex shaders.
2. A joint palette per instance: a storage buffer of joint matrices, written each frame and indexed by an offset in the push constants.
3. Import: read `skin`, `inverseBindMatrices`, the node hierarchy and `animation` channels with cgltf. Keep the skeleton instead of baking nodes to world transforms the way the static path does.
4. Sampling and blending: either our own (glTF channels are linear, step or cubic spline per joint; enough for a few clips) or ozz-animation, which is a complete runtime with sampling, blending, IK and a glTF importer. ACL compresses clips and matters only once there are many of them.
5. Bounds: skinned objects need conservative bounds for culling and shadows.

## Animation and collision

The simulation must not depend on animation, because the server and client have to agree on every hash.

- **Movement** stays a capsule in the physics world, as now.
- **Hits and reach** (aiming at a limb, carrying, a seat's reach check) use kinematic shapes attached to bones. These are posed from deterministic state: the seat a character is on and its seat kind, the carry target, the walk phase derived from velocity. Not from blended client-side animation.
- **The renderer** may add anything on top (blending, IK to hand grips, secondary motion), since none of it feeds back.

Until skinning lands, characters stay rigid-piece puppets: the body turns toward a seat and both arms point at its handle.

## Order of work

1. Load glTF props through the existing static path, with validation and packing in the build.
2. Blender scripts for the first parametric parts (propeller blade, envelope). Their collision stays in code.
3. Skinned vertex format, joint palette and glTF skin import, starting with one humanoid and an idle and a walk clip.
4. Bone-attached kinematic shapes for characters.
5. Creatures.

## Sources

- [Blender glTF 2.0 add-on manual](https://docs.blender.org/manual/en/latest/addons/scene_gltf2.html), [export_scene API](https://docs.blender.org/api/current/bpy.ops.export_scene.html), [geometry nodes instance export task](https://developer.blender.org/T94953), [headless glTF export notes](https://note.com/mon38/n/n5fe13b9a4cb3?hl=en)
- Blender MCP: [3D AI Studio](https://www.3daistudio.com/3d-generator-ai-comparison-alternatives-guide/blender-mcp), [The AI Architects](https://theaiarchitects.com/blog/blender-mcp), [ChatForest review](https://chatforest.com/reviews/blender-mcp-server/)
- AI generators: [Meshy vs Tripo](https://oryn.dev/blog/meshy-vs-tripo), [Fuser comparison](https://fuser.studio/articles/best-ai-3d-model-generators), [MetaCreations overview](https://metacreations.com/3d/ai-3d-model-generators/)
- Rigging: [Ludo.ai auto-rigging comparison](https://ludo.ai/compare/best-ai-auto-rigging-tools), [Voyager Mixamo alternatives](https://voyager.so/blog/mixamo-alternative), [Vi3W creature rigging guide](https://vi3w.in/guides/mixamo-alternative), [Meshy auto-rigging comparison](https://www.meshy.ai/blog/best-ai-auto-rigging-tool)
- Packing and validation: [gltfpack README](https://app.unpkg.com/gltfpack@0.23.0/files/README.md), [meshoptimizer releases](https://github.com/zeux/meshoptimizer/releases), [KHR_texture_basisu](https://github.com/KhronosGroup/glTF/pull/1612)
- Animation runtime: [ozz-animation](https://awesomeopensource.com/project/guillaumeblanc/ozz-animation), [ACL](https://nfrechette.github.io/2018/07/21/acl_v1.0.0/)
