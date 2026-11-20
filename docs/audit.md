# Documentation and implementation audit

Audit date: 2026-11-16. This describes the working tree at that date, including the in-progress
multiplayer, build-output, and diagnostics changes; it is not a review of a clean release tag.

The implementation is the source of truth for current behavior. Factual discrepancies were
corrected in [main.md](main.md) and [styles.md](styles.md). Where a documented design is better
than the current implementation, the design is preserved below for a separate code change.
No application, build, launch, or test code was changed by this audit.

## Scope and method

- Traced build/launch, terrain generation and replication, rendering, input/UI, physics, task
  lifetime, logging, and profiling statements to definitions and their actual call sites.
- Checked the three Markdown documents. `narratives.md` is fictional worldbuilding rather than
  a shipped-feature claim; its creative content was left untouched. `prompt.txt` is an earlier
  design discussion, not current status, and was also left untouched.
- Distinguished declarations and available helper APIs from features actually invoked by the
  application. In particular, declaring a render target or collision API does not wire it into
  a frame or simulation tick.
- Saved SHA-256 hashes of source/build/launch/test files before editing documentation and compared
  them afterward. Existing code changes in the working tree were preserved.

## Corrected factual discrepancies

| Topic | Prior statement or ambiguity | Current implementation and documentation resolution |
| --- | --- | --- |
| Chunk layout | One terrain paragraph still advertised optional 16³ chunks, contradicting the fixed-size section. | [Terrain](../src/gameplay/terrain.hpp) fixes 32³ cells and 16 LODs. Removed the stale option claim and described size as part of the world format. |
| Default mesher | The terrain overview described marching tetrahedra as the conversion path without naming the default. | [Render manager](../src/target-client/graphics/terrain_render_manager.hpp) defaults to cubic; F5 switches cubic/smooth. Smooth-only boundary behavior is now labeled as such. |
| Authority/replica ownership | Older attention text could be read as every client's camera contributing to one server-side interest union. | [Client interests](../src/target-client/gameplay/client_state.cpp) belong to each replica. [Sessions](../src/network/session.cpp) request edited chunks from a separate authority world. Unions are local to one partition; camera POIs are not replicated. |
| Canonical edits | The world description did not distinguish server CSG from client terrain data. | The authority retains CSG. Replicas receive bounds and full sampled snapshots and reject brush execution. The overview now makes that distinction explicit. |
| Collision and space queries | Future LOD0 colliders and coarse-chunk queries appeared alongside implemented terrain behavior. | [Physics helpers](../src/physics/physics_world.hpp) exist, but no terrain collider installation is wired into the app. `sample_open_space` compares a center SDF sample to a radius. Marked the larger design as pending. |
| Extraction | Discussion of material bulk density could imply extraction already produced mass or inventory items. | [Commands](../src/gameplay/game_state.cpp) return an estimated pre-edit solid volume and edit ID. No mass/inventory update exists. |
| Caches and scheduling | Several statements implied unconditional progress guarantees or a shared cache across replicas. | Published chunks belong to their world; topology uses a process-wide seed/root cache. There is no eviction policy. Bounded jobs/cached plans help progress but cannot guarantee fine terrain at every moving viewpoint. |
| Rendering API | Custom view/target fields and scene stacking were described as available behavior. | [Renderer submission](../src/target-client/graphics/renderer.hpp) ignores those fields; see D1 below. Renamed the mistaken `rendered_scene` heading to the actual `render_scene` class. |
| Render passes | Deferred rendering was described as meshing, shading, and lighting stages. | The active pipeline has shadow passes, a geometry G-buffer, and a material/lighting/fog resolve. CPU terrain meshing is separate. |
| Input | Input was described as polled rather than event-driven. | [GLFW callbacks](../src/target-client/input/input_state.cpp) collect state; `new_frame` clears edges before event polling, then UI/gameplay consume the frame state. |
| UI dispatch | The DOM analogy could suggest browser-style propagation through all ancestors. | [Interaction](../src/target-client/ui/dom_interaction.hpp) resolves one nearest eligible handler. Capture listeners run before normal dispatch without automatically consuming it. Same-tree clear/rebuild requires explicit reset. |
| Profiler synchronization | The diagnostics overview claimed no locks on the hot path. | [Capture markers](../src/perf/capture.cpp) lock their per-thread buffer even while disabled, retaining active scopes for a later global start. Controller synchronization is separate. |
| Capture shutdown | Shutdown was said to join background workers before stopping the capture. | Only client/replica groups are explicitly joined at that point. Local-server work is joined later during session destruction; see D3. |
| Report names | The profiler section still showed `perf_capture_<epoch-ms>_<id>`. | Names now include PID, process-start microseconds, capture milliseconds, and capture ID. The log section and profiler section agree. |
| Logging guarantees | Durable/allocation-free wording did not distinguish message formatting from sink setup. | [Logging](../src/log/log.hpp) uses an 8,192-byte message buffer; sink/path/run-ID setup may allocate/fail. `fflush` is not a power-loss durability guarantee. |
| Path flags | Repeated path flags sounded like equivalent search lists for all consumers. | Assets/shaders are searched; only the first log path is used. Config paths have no active loader. Save-slot roots are reserved; host checkpoints use their explicit host argument. Defaults and cwd dependence are now stated. |
| Build outputs | The agreed cwd/output layout could be mistaken for something enforced by process startup. | [CMake](../CMakeLists.txt), [VS Code](../.vscode/launch.json), and CTest set the standard layout/cwd. The executable itself does not call `current_path` to force a new cwd. All build trees/configurations share the artifacts path. |
| Build examples | A bare configure could retain client/test OFF settings or omit optimization on a fresh single-config tree. | The normal example explicitly selects Ninja, RelWithDebInfo, and all three target groups. The headless example explicitly enables its server target. |
| Test coverage | Optional Python process checks were described without their full build conditions. | They require client, server, tests, and an available Python interpreter. Production retries and VS Code startup do not depend on Python. Utility modes do not accept the test-only output flag. |
| Build ID | A matching project fingerprint could be read as a fingerprint of all build inputs. | [Identity generation](../CMakeLists.txt) hashes selected project/CMake files, including test-only files under `src`. It excludes actual dependency contents, compiler/SDK binaries, build type, and compiler flags. Cross-toolchain bitwise terrain equality has not been established by the ID. |
| Save restore | Session/tick restart wording did not describe the replayed tick counter or strict compatibility. | [Checkpoint loading](../src/network/session.cpp) uses one internal command/tick per saved edit and a temporary player. Original live ticks/history are not restored. A present corrupt/incompatible main file does not trigger backup fallback. |
| Network retries | A 250 ms retry statement could imply a fixed attempt rate and that all errors retry. | [TCP](../src/network/tcp.cpp) delays 250 ms after transient failures, limits pending attempts to three seconds and initial connection to 30 seconds. DNS is synchronous/outside that deadline; non-transient setup failures fail immediately. |
| Startup/session features | "Server" and "game state" wording could imply New Game hosts a listener, persists saves, or enables physics. | New Game is an unsaved in-process server/replica pair with no TCP listener. Normal loops do not request physics. Headless simulation only advances an empty state unless another caller supplies work. |
| Coding guide | Header-only wording did not match the extensive `.cpp` implementation split; the boolean example used a predicate prefix on a void mutation. | Updated the implementation-placement description and predicate example. Naming/nesting conventions remain preferences, with existing nonconformance explicitly acknowledged. |

## Better documented designs retained without code changes

### D1. Caller-selected render views and final targets

The original non-owned-final-target design is useful for offscreen previews, multiple views, and
composition, and should be retained. `gpu_render_view` already owns only intermediate images, and
[`render_submit_desc`](../src/target-client/graphics/render_scene.hpp) exposes `p_view`, `color_targets`, and
`depth_target`. However, [`renderer::render_submit`](../src/target-client/graphics/renderer.hpp) forwards none of
those fields to `draw_frame`; frame recording selects the renderer's own frame-slot view and window
image. A caller supplying another target currently gets the window path.

A later fix should either honor those fields with appropriate attachment/lifetime handling or
explicitly reject unsupported custom submissions. Their presence alone must not be advertised as
working offscreen/stacked rendering. No rendering code was changed in this audit.

### D2. Exactly one cursor conversion to framebuffer pixels (resolved after audit)

The documented goal of framebuffer-aligned timeline interaction is correct. The input callback in
[`input_state.cpp`](../src/target-client/input/input_state.cpp) already multiplies logical cursor coordinates by
the framebuffer/window ratio. At the time of the audit, [`application::run`](../src/target-client/app.cpp) copied
that state and applied the ratio again before `timeline.update`, whose hit tests consume framebuffer
coordinates directly.

For example, at a framebuffer/window ratio of 1.5, logical x=100 became framebuffer x=150 in the
callback and x=225 in the timeline input. The intended timeline coordinate is 150. This is a static call-path finding,
not a claimed observation from a live HiDPI GUI test. Code was left unchanged during the audit.

The subsequent bug fix removes the application's second conversion and passes `ui_input` directly
to `timeline.update`. The input callback remains the single conversion boundary. Existing native
timeline interaction checks exercise framebuffer-pixel hit tests; they do not exercise a live
GLFW window with differing logical and framebuffer sizes. After the fix, all four executable
targets rebuilt, all seven CTest checks passed, and the profiler capture checks passed.

### D3. Join the whole local session before the shutdown capture stops

The old documented shutdown ordering would give more complete profiling coverage. In
[`application::run`](../src/target-client/app.cpp), `close_session` closes the client mesh manager and replica
game-state task groups, then `finish_perf_capture` stops capture. The owning `client_session`
remains alive until later. Its local server joins snapshot jobs in
[`server_session::impl` destruction](../src/network/session.cpp), after capture has already stopped.

A later change should provide an explicit whole-session close/join boundary and use it before
the final shutdown capture stop. This should not turn an interactive F7 stop into a blocking wait:
the existing immediate stop/clipping semantics are intentional. No teardown or capture code changed.

### D4. Planned gameplay integrations remain planned

- **Camera policy:** the client-state API comment describes a game-state policy gate. The running
  client reads its replica's default policy, while the [protocol](../src/network/protocol.hpp) has
  no camera-policy message. Server-directed camera restrictions/cutscenes would need replication;
  the current spectator policy should not be represented as a replicated gameplay permission.
- **Terrain physics:** static mesh helpers do not constitute terrain collision integration.
  LOD0 collider installation and coarse-first gameplay space queries remain useful designs, but
  should be implemented as gameplay/physics work rather than inferred from render meshes.
- **Authored origin experience:** `prompt.txt` proposes special origin rules. The current generator
  is seed-driven throughout, and the client starts at `(0,2,5)` looking toward zero. No authored
  origin terrain/spawn feature was introduced to make that historical note appear implemented.
  The same note's older concern about movement not triggering generation has been addressed by
  the current camera-interest publication and per-iteration loader servicing.
- **Third-party header isolation:** the style guide's intent to hide heavyweight includes is worth
  retaining, but the PCH currently still includes Jolt/platform APIs and client Vulkan/GLFW APIs.
  No PCH restructuring or header/implementation migration was performed here.

## Additional design concern exposed by the comparison

At the time of the audit, terrain checkpoints were tied to the complete project build ID, even
though they contained only the seed and CSG edits. A profiler, shader, CMake, or comment-only change
could reject an otherwise compatible save. The audit proposed separating an explicitly versioned
persistent world format from live peer-build compatibility and left code unchanged.

**Resolved in a subsequent checkpoint fix:** [`terrain_checkpoint.cpp`](../src/gameplay/terrain_checkpoint.cpp)
now owns an independent format/world-version codec. Legacy protocol-1/2, 32-cell checkpoints can
load across build IDs and preserve an untouched `.legacy` archive before the next save upgrades the
file. World-generation versions and chunk layout remain compatibility checks. Live peers still
require matching executable project build IDs and network protocol versions. `main.md` records the
new behavior; the unchanged-source/hash results below refer to the original documentation audit.

The ID also omits actual compiler/dependency/SDK inputs. Matching IDs are the connection policy;
they are not evidence that two toolchains produce identical local base terrain. This audit did
not validate mixed-Windows/Linux generation or change the agreed connection policy.

## Remaining source-comment and style discrepancies

Source files were deliberately left byte-for-byte unchanged, including these stale comments.
Comment-only edits under the hashed source paths would still change peer/checkpoint build identity;
the correct facts are recorded here without causing that change during a documentation audit:

- [`log.hpp`](../src/log/log.hpp) says the message buffer is 512 bytes; the array is 8,192 bytes.
- [`runtime/launch.hpp`](../src/runtime/launch.hpp) refers to `app.cpp::resolve_save_slot_path`, which
  no longer exists. The actual CLI paths and unimplemented slot-root behavior are documented above.
- [`physics_world.hpp`](../src/physics/physics_world.hpp) refers to a "Gravity and Temperature"
  document section that is absent. The current wrapper sets gravity to zero; the new physics/origins
  section documents actual behavior without inventing the missing deferred design.

The coding guide's `wz_` predicate convention and trailing-return examples are not followed
uniformly: networking APIs include `ready()`, `closed()`, and `connected()`, and some internal
helpers use ordinary `void` definitions. These are style inconsistencies, not evidence that those
APIs behave differently. A broad naming/placement cleanup was not performed as a documentation fix.

## Validation and limits

Validation checks documentation links, advertised CLI flags against the executable's help,
fixed layout constants, target/test output paths, and the source-file hash baseline. Existing
CTest checks provide regression evidence for the described CLI, command/session, profiler,
timeline, and one-peer process paths. Their results do not establish custom render-target support,
live HiDPI correctness, terrain collision integration, or mixed-OS deterministic generation.

Checks completed for this audit:

- All **133** baselined source/build/launch/test files remained byte-for-byte unchanged.
- All **35** local Markdown links resolved.
- All **12** documented runtime flags appeared in the executable's help; all five documented
  test-mode/output flags were present in the test entry point. CMake/CTest flags and literal
  path/option examples were checked separately from game flags.
- All **seven** CTest entries used `build/artifacts` as cwd. Client/server build IDs still matched
  the existing `4b2370eb413869235376810a830f9f5546c433ad5615a2934ea664230d948f88` build.
- `ctest --test-dir build/cmake --output-on-failure`: **7/7 passed**.

No new behavior tests were added for the documentation-only audit. Findings D1–D3 were unfixed at
that point. The subsequent D2 fix is recorded above; D1 and D3 remain open. The audit's passing
tests must not be presented as validation of those missing paths.
