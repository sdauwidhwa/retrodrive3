# RetroDrive

Game targeting Linux and Windows, built natively on each system.

- vulkan 1.4
- GLFW
- GLM
- DXC (lib shipped with application, compile to SPIR-V at runtime)
- Jolt Physics
- web assembly engine (not planned)
- web assembly peripheral for player building wasm artifact (not planned)

This file describes the current implementation, with future work labeled explicitly.
[Documentation audit](audit.md) records discrepancies, source evidence, and intended designs that
remain unimplemented. [Styles](styles.md) contains coding preferences; it does not claim uniform
conformance. [Narratives](narratives.md) is fictional worldbuilding, not a list of shipped gameplay
systems. `prompt.txt` preserves earlier design discussion rather than current implementation status.

## Executable source tags

Gameplay and presentation compile directly into the combined `client` executable. Project code is
not split into libraries. [Python build discovery](build.md) automatically selects translation units
from directory tags in three independent groups: target, platform, and build type. Untagged files
are shared; an absent tag group imposes no restriction. Every tag present must match, so
`target-client/target-test` code is included only in client tests. Client code lives under
`src/target-client`; production entry points use `src/target-runtime`, while test code uses
`target-test` directories. No per-file CMake catalog remains. The build switches are CMake options,
not executable arguments:

- `RETRODRIVE_BUILD_CLIENT=ON`: combined simulation/client executable and its graphics dependencies.
- `RETRODRIVE_BUILD_SERVER=ON`: dedicated `server` executable using shared/headless sources.
- `RETRODRIVE_BUILD_TESTS=ON`: `retrodrive_tests`, plus `retrodrive_client_tests` when the client is enabled.

All default to ON. Production executables exclude test translation units and legacy self-check
includes. Test targets compile their selected project sources directly, with test support enabled.
Headless sources/PCH contain no Vulkan/GLFW includes; a configuration with the client disabled does
not fetch graphics dependencies or find Vulkan/DXC.

```sh
cmake -S . -B build/cmake -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DRETRODRIVE_BUILD_CLIENT=ON -DRETRODRIVE_BUILD_SERVER=ON -DRETRODRIVE_BUILD_TESTS=ON
cmake --build build/cmake --target client server retrodrive_tests retrodrive_client_tests -j 4
ctest --test-dir build/cmake --output-on-failure
```

The standard workflow uses two directories: `build/cmake` contains CMake state and intermediates;
`build/artifacts` contains all executables, runtime DLLs, debug symbols, and copied shader sources.
VS Code launches and CTest use `build/artifacts` as their working directory. Asset, shader, log, and
save locations are passed explicitly by the relevant launch configurations. The program itself
does not change cwd: manual launches must select it, and relative arguments/defaults resolve against
the caller's cwd. Artifacts always go to the source workspace's `build/artifacts`, even when a
different CMake binary directory is selected. Multiple configurations/build trees share those
filenames; they do not provide separate runnable installations.

Test diagnostics live under `build/artifacts/test-output`. For test modes such as `--terrain` or
`--profiler`, put the mode first, followed by `--output-directory <path>` and any common `--path-*`
arguments. Production executables and shared utility modes such as `--build-id` do not accept the
test output option.

With client, server, and tests enabled and Python found, CTest adds two process checks:
`tests/launch_parity.py` exercises matching arguments/errors without opening a window;
`tests/network_process_smoke.py` checks each actual host executable with one network peer at a time.
Python 3.10+ is required for build discovery and identity generation; it is not used by production
connection retries or VS Code launch synchronization. `path_source_selection` also validates native
automatic discovery and multi-config filtering. VS Code's configured toolchain is Clang plus Ninja;
CMake requires C++23 and CMake 3.24 or newer, and the client build requires Vulkan 1.4 development
files and DXC.
The CMake options are cached; the normal configure command above explicitly restores all three
target groups after a headless-only configuration.

For a dedicated build without graphics dependencies:

```sh
cmake -S . -B build/cmake -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DRETRODRIVE_BUILD_CLIENT=OFF -DRETRODRIVE_BUILD_SERVER=ON -DRETRODRIVE_BUILD_TESTS=OFF
cmake --build build/cmake --target server -j 4
```

`client --build-id` and `server --build-id` print the same compatibility ID for the same source/configuration.
The Python-generated SHA-256 ID normalizes CRLF line endings and hashes the fixed chunk layout,
production source/header/`.inc`/HLSL files, Python build scripts, CMake scripts/templates, and
`CMakeLists.txt`. Files requiring `target-test` are excluded regardless of location. All platform
and build-type variants are included in the fingerprint, even when not compiled by this target.
It is independent of executable bytes, OS, selected targets, build type, and compiler flags. It
does not hash the actual compiler, SDK, or fetched dependency contents. Windows/Linux checkouts
can therefore have the same project fingerprint; that alone does not verify bitwise identical
floating-point generation across toolchains. Server player registration rejects a mismatched
build ID or chunk size before allocating an identity. Every peer must use the same chunk size; it is
fixed at 32 cells in the world format, not a build or per-client rendering option. The TCP handshake enforces these checks before assigning a player ID.

Both executables support `--headless-simulate <ticks>` for a finite simulation smoke run without a
window/device. This does not listen on a network socket, request terrain, or enable physics: with
no commands it advances an otherwise empty game state. Game executable examples below use
`build/artifacts` as the shell working directory. Run CMake and Python test scripts from the
repository root:

```sh
./client.exe --headless-simulate 60
./server.exe --headless-simulate 60
```

## Process arguments

The combined and headless binaries use one parser (`runtime/launch.cpp`) and the same non-graphical
mode dispatcher (`runtime/headless.cpp`). Every option below has identical syntax, validation,
ordering rules, and meaning in both binaries. Only opening presentation requires a client-enabled
build; `server` with no mode explains that requirement rather than attempting graphics startup.
`--help` lists the common interface. Both executables can host the same IPv4 TCP server.
Joining opens presentation in the combined build; the headless build joins as a console observer.
Standalone `--load-game`/`--create-saved-game` remain placeholders.

For example, either executable accepts the same host invocation:

```sh
./client.exe --headless-server 7777 ../../saved_game/default --path-logs ../../logs/host
./server.exe --headless-server 7777 ../../saved_game/default --path-logs ../../logs/host
```

The runnable simulation smoke mode also accepts global paths before or after its mode argument:

```sh
./server.exe --path-logs ../../logs/server --headless-simulate 60
./client.exe --headless-simulate=60 --path-logs ../../logs/client
```

Argument syntax, values, and mode conflicts are checked before dispatch; resources and connections
are resolved later. Build-ID/help queries do not initialize logging or
create directories; adding an unknown flag to either query is still an error. Launch modes, including
queries and finite simulation, are mutually exclusive. Values support both `--name value` and
`--name=value`; `--headless-server=7777 save_path` supplies its second value as a separate argument.
A separate option is not consumed as a missing value. To use a value beginning with `--`, use the
explicit equals form (or a relative path such as `./--folder`).

Each `--path-*` option may be repeated, with these current consumers:

| Option | Current behavior |
| --- | --- |
| `--path-assets` | The client searches the supplied directories for its required font atlas. Without an override, startup picks the first existing `assets` directory at cwd or up to two parents. |
| `--path-shaders` | The client searches supplied directories for `simple_object.vert.hlsl`, then uses that source directory for its pipelines. Without an override, startup chooses from cwd/ancestor source and `shaders` directories. |
| `--path-logs` | Only the first supplied path is used for logs and production profiler reports. The default is `cwd/logs`. |
| `--path-config` | Parsed and retained; there is no active configuration-file loader or default config directory yet. |
| `--path-saved-game` | Parsed as a save-slot root and defaults to `cwd/saved_game`; the menu has no save-slot implementation. Host checkpoints use the separate explicit `--headless-server` path. |

`--path-shaders` is active: the renderer reads HLSL sources and compiles them with DXC at startup.
CMake copies those sources to `build/artifacts/shaders`; VS Code passes that directory explicitly.
Headless modes accept the common resource flags but do not create a renderer or load those assets.

### Global

```
--help
--build-id
--path-assets     <path>
--path-shaders    <path>
--path-logs       <path>
--path-config     <path>
--path-saved-game <path>
```

`--path-saved-game` reserves a root folder for save slots. The host uses the explicit path supplied
to `--headless-server`; its terrain checkpoint is separate from the future full gameplay save system.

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
--multiplayer-join <host>:<port>
```

Connects using IPv4 or a DNS name, validates the build/chunk handshake, and enters the game.
The headless executable performs the same handshake and stays connected as a console observer.
DNS resolution is synchronous, outside the retry deadline, and a DNS error fails immediately.
After resolution, transient initial TCP failures (such as refusal, timeout, or an unreachable host)
are retried after a 250 ms delay, for up to 30 seconds, rotating through the resolved IPv4 addresses.
Other socket/setup errors fail immediately. Each pending attempt has a three-second
limit. Once TCP connects, a separate ten-second build-handshake timeout starts. Established-session
disconnects are reported without automatic reconnect or command replay.

### Launch headless server

```
--headless-server <port> <save_game_path>
```

Listens on all IPv4 interfaces at TCP port 1..65535; runs fixed 60 Hz authority ticks.
Both executables use the same server code and worker snapshot generation. Ctrl+C stops and saves.
Launch-mode options are mutually exclusive.

## Application flow
### Menu

`app_mode::main_menu` is a real DOM tree (New Game / Load Game / Multiplayer / Quit), laid out and
interacted with every render frame, with no gameplay tick running beneath it. New Game constructs
an in-process server and a separate world replica, connected through the same encoded messages
as TCP play. Load Game logs that it is not implemented and remains on the menu. The accumulator
is reset at the transition. This local New Game session is unsaved and opens no TCP listener;
network hosting and terrain checkpointing use `--headless-server`. Multiplayer points to
`--multiplayer-join host:port`; there is no address entry UI yet. Quit calls
`rendered_window::request_close()`.

### In game
The client pumps its session each frame. New Game advances the local server on fixed ticks; a
remote client never ticks an authority. Terrain loading generates the replica's unedited base from
the agreed seed. Client mesh workers and GPU uploads consume the resulting cached terrain data.
F3 displays the server-assigned player and latest received terrain revision. The spectator uses
Y-up navigation with no physical gravity. `game_state::camera` is read from the local replica;
camera policy is not present in the network protocol and is not currently replicated from a host.

## Multiplayer
`network/session.cpp` owns both local and TCP sessions. Terrain commands follow this route:

```text
client intent -> connection-bound player -> server command queue -> fixed gameplay tick
             -> edit bounds + command result -> requested authoritative chunks -> client mesh
```

The client never runs a brush, CSG edit, or extraction estimate. Bounds are result metadata, not
brushes. A replica rejects command execution and local generation for any chunk intersecting an
edited region. It requests complete chunk snapshots (content, vertex SDF, density, server version,
source revision, edit watermark) at each required LOD. Unedited chunks remain deterministic local
generation. The server retains its CSG privately for gameplay and lazy generation of requested chunks.

Initial join receives the seed, server player ID, and ordered historical edit bounds before ready.
Only then can local base loading start. Later notices invalidate intersecting data; old drawable
terrain remains until replacements arrive. Stale snapshots cannot clear a newer invalidation.
Server jobs whose edit watermark changed are retried. Reconnect receives the same metadata and
requests current data again, with a new player ID. Receipts and extraction/command results travel
separately from geometry. Client commands are sent serially through their receipt, preserving sequence
semantics even when a command is rejected.

The wire format uses explicit little-endian integers and IEEE double bits; no C++/GLM object layouts.
Transport handles partial sends/receives, bounded framing/backlogs, and handshake timeouts. There are
at most 16 connections, eight outstanding chunk requests per peer, two running snapshot jobs per peer,
and 65,536 terrain edits per server session, plus a 4,096-command ingress queue. In the combined
application pool, snapshot jobs use priority 14 and local base generation uses 13. The headless
pool has one priority level and no camera-driven base loader.
This first transport is IPv4 TCP; account authentication, entity replication, compression/deltas, and
terrain history compaction are future work. Build compatibility binds a connection to a server-assigned
player; it is not an account login.

The host checkpoints the seed and private terrain CSG to `<save_path>/terrain.bin` when changed,
at most once per second, and on Ctrl+C. It writes a temporary file and keeps the prior checkpoint
as `.bak`; startup recovers the backup if the main file is absent. Saved-world compatibility is
independent of executable build IDs and live network protocol versions. The dedicated
`gameplay/terrain_checkpoint.cpp` codec writes format version 1, world-generation version 1,
32-cell layout, seed, ordered CSG records, and a checksum using explicit little-endian fields.
Bump `terrain_system::k_world_generation_version` when seeded generation or CSG semantics change
incompatibly; bump `k_checkpoint_format_version` when the file representation changes. The loader
rejects unsupported versions, different chunk sizes, corrupt/truncated data, and invalid edits.
It does not silently reset the world or fall back to `.bak` when an existing main file is invalid.

Legacy checkpoints written with network protocol 1 or 2 and 32-cell chunks are imported as world
version 1 regardless of their old executable build ID. After successful validation/replay, their
original bytes are copied to `terrain.bin.legacy` (or the next `.legacy.N` name if occupied). Loading
leaves the original file unchanged; the next save writes the independent format. The legacy archive
survives normal `.bak` rotation. New checkpoints contain no executable build ID or live protocol
version, so unrelated code, profiler, rendering, or networking changes do not invalidate them.
Live connections still require matching project build IDs, protocol versions, and chunk sizes.
`terrain_checkpoint_compatibility` in CTest covers migration, archive preservation, field equivalence,
backup recovery, and rejection of corrupt or incompatible saves.

This persists terrain only. Loading recreates a temporary server player and replays each saved CSG
edit as one internal command/tick, then disconnects that player. The restored tick count therefore
starts at the number of replayed edits; original live ticks, player/command histories, and original
application times are not restored. Player IDs remain scoped to the new session. File flush/close
and backup rotation are not an OS-level durable transaction or an acknowledged-command durability
guarantee. Debugger Stop/forced termination does not run the Ctrl+C save path.

### Manual first multiplayer check

In VS Code, select **multiplayer: 1 server + 2 clients** in Run and Debug and press F5.
The compound builds both targets and launches the host on port 7777 alongside two joining clients.
Clients retry until the listener starts; no Python launch helper is required. It uses the existing
CodeLLDB debugger. Each process has its own `logs/vscode-*` directory; terrain saves to
`saved_game/vscode-multiplayer`. All three use `build/artifacts` as cwd and receive explicit paths
for resources, logs, and saves. Stopping one compound debug session stops all three.

Run these in separate terminals with `build/artifacts` as cwd:

```sh
./server.exe --headless-server 7777 ../../saved_game/network-test --path-logs ../../logs/server
./client.exe --multiplayer-join 127.0.0.1:7777 --path-assets ../../assets --path-shaders ./shaders --path-logs ../../logs/client
```

1. Use the same build ID and chunk size. Fly to terrain (right mouse look, WASD/Space/Ctrl, wheel for speed).
2. Left click extracts, middle click adds solid, eight metres ahead with a three metre radius. Check the
   applied tick/extraction log and eventual mesh update; F3 should show an advancing terrain revision.
3. Close and reconnect the client to the still-running server. Revisit the same coordinates: the edit
   should remain. Optionally stop/restart the host with the same save path and check it again.
4. Optional two-client manual check: launch a second client with a separate log path, move both to
   the same coordinates, edit from either client, and verify both converge. Close one during loading
   and verify the other continues. This two-client integration check is deliberately not automated yet.

CTest's `authoritative_terrain_network` covers one peer at a time: codec/truncation, fragmented TCP,
replica guards/stale revisions, local play, remote edits/extraction, cache invalidation, reconnect,
build rejection, and terrain checkpoint restore. GUI mesh appearance and mixed Windows/Linux runtime
behavior still require the manual check.
`single_client_host_process` additionally launches the actual combined and dedicated hosts in turn,
checks full surface snapshots and ship spawn/control/despawn, waits for autosave, and verifies
identical terrain data after restart.

## Simulation commands and session ownership

`game_state` owns authoritative terrain and optional physics. Its terrain accessor is read-only to
clients. `client_game_object` / `client_game_object_registry` are the client component/transform tree
and live in `client_state`, including interpolation and render bindings. They never own or destroy
authoritative physics bodies. Their pool handles are local presentation references, not
server/network entity IDs.

The server designates player, ship, accepted-command, and terrain-edit IDs. A client request contains its
connection-local sequence and a typed payload, with no proposed world/command identity. The caller
supplies the connection-bound server-assigned player identity separately. Local play uses the same
message codec and server ingress through an in-process channel in the combined executable. Ingress validates membership, sequence, payload,
and queue capacity without mutating the world. The next fixed simulation tick applies the accepted
batch in server receipt order, before physics, and returns server IDs and the actual applied tick.
Clients collect only their own results. Disconnect removes queued requests/results; reconnect gets
a new player ID. IDs and sequences are scoped to a game session. A closed session rejects commands.

`task_group` owns callback lifetimes on the shared application worker pool. Each terrain loader and
client mesh manager has a group; dependent groups attach to their owning `game_state`'s parent group.
Closing that state closes/joins its dependent groups before its world storage is destroyed. A local
client session contains separate replica and authority states; closing the replica alone does not
join the authority's groups. Closing releases unstarted callback captures immediately, signals running
jobs, and waits for those callbacks/captures to finish. Pool shutdown drops queued tickets and rejects
new submissions. Exceptions from scoped jobs are reported back to the owner instead of escaping a
worker. The application no longer shuts down the whole pool when a session ends.

The mesh manager's explicit close also cancels pending uploads, hides/removes render objects, and
retires active/staged GPU meshes on the render thread. Call it before releasing the client/renderer;
RAII task-group cancellation remains the fallback on all destruction paths.

### Physics and origins

`game_state::request_physics()` lazily creates the server Jolt world; replicas and closed sessions
reject this request. Spawning the first ship enables physics in local or dedicated-server play.
Sessions that never spawn a ship leave physics uninitialized. Jolt runs synchronously on the
simulation thread with its single-threaded job system, sharing no bodies with the client and
creating no extra worker pool. The wrapper uses zero gravity and zero body damping, local float Jolt coordinates, and a
separate absolute double-precision world origin with explicit rebasing. Client render origins do not
move that simulation origin. Terrain collision integration, gravity fields, and temperature
simulation remain unimplemented.

### Ship physics prototype

This first milestone supplies a fixed 2 x 1 x 4 m, 1,000 kg rigid-body ship. Each player can own one;
there are at most 64 ships per server. Spawn positions are bounded to +/-4,096 m on each axis around
the initial simulation origin. This is a local-area prototype; automatic physics-origin management
for distant simultaneous players is not implemented. Ships collide with other ships, and currently
pass through procedural terrain. Construction editing and compound part colliders are subsequent
milestones. Terrain checkpoints do not save ships.

In a local New Game or joined session:

- **F9** requests a ship 10 m ahead of the spectator camera and enters piloting after the server spawn.
- **F10** toggles piloting/spectating; **Delete** requests despawning your ship.
- While piloting, **W/S**, **A/D**, and **Space/Left Ctrl** request ship-local forward/backward,
  lateral, and vertical thrust. **Up/Down** pitch, **Left/Right** yaw, and **Q/E** roll.
- The chase camera follows the interpolated server pose. Spectator camera movement remains local.
  The profiler modal blocks ship controls; spectating sends zero thrust/torque. Existing momentum
  remains until changed by forces or collisions.

Motion controls contain normalized ship-local axes. The server chooses a nearby free spawn slot if
the requested location overlaps another ship and checks ownership for controls and despawning. It
applies up to 10 kN per thrust axis and 5 kN m per torque axis during fixed ticks, and expires input
after 0.25 simulation seconds without refresh. Disconnect removes the player's ship on the next
server tick. Ship IDs increase within a session and are not reused after despawn.

Protocol version 2 adds ship commands/results and complete ship snapshots containing server tick,
simulation time, ID, owner, double-precision world position, rotation, and linear/angular velocity.
At the normal 60 Hz simulation rate, motion snapshots are sent every three ticks (20 Hz). Joining
clients receive a baseline before ready. Snapshots carry complete membership so a later snapshot
also repairs a skipped spawn/despawn update. Motion is queued before bulk terrain results and
skipped while queued outbound data is at least 256 KiB; existing TCP bytes cannot be preempted.

Unsent client controls coalesce to the latest intent and use the existing sequenced command path
at up to 20 Hz. Spawn, despawn, and terrain commands retain their ordered queue. Replicas retain at most
32 ship snapshots. Presentation interpolates on a clock targeting a 100 ms delay, clamps at the
last received pose during stalls, and applies newest membership immediately. No client physics,
prediction, or extrapolation runs, including for the local player's ship. Local play uses the same
codec, replica, and interpolation path.

`ctest --test-dir build/cmake -R ship --output-on-failure` runs headless force/torque, ownership,
timeout, collision, codec, local/TCP replication, sequential reconnect/baseline, and despawn checks,
plus display-free client controls/camera checks. `single_client_host_process` exercises ship
spawn/control/despawn against each real host executable. For the manual two-client check, use the
existing VS Code compound, spawn one ship in each client, and verify both clients see both moving
ships. Actual GUI appearance and mixed-OS runtime behavior still need that manual check.

## Gameplay world and terrain
The world is generated by a seed.  
The topology is a web of capsule-shaped links (15 km radius) and spherical junctions (25 km
radius), with one deterministic jittered junction per 150 km grid cell. Candidate links are
limited to 220 km and selected by a seeded 0.5 spawn probability. There is no world gravity field.

Current attempt is v4 direct cascade compute.

The world has 16 LODs and a fixed chunk size of **32^3 cells**. The authoritative representation
is a procedural signed field plus server-owned sparse edits; chunks cache sampled SDF and density
data. There is no alternative chunk-size configuration. The current dimensions are:

**upward, coarse, large**   
LOD15 **Root chunk** 8192m cell, 262144m chunk  
...  
LOD0  **Leaf chunk, canonical** 0.25m cell, 8m chunk  
**downward, detailed, precise, small**   

On the authority, canonical terrain is a continuous, deterministic signed-distance field plus an
ordered sparse set of terraform CSG commands. A client replica has no CSG history: it combines local
unedited base generation with received authoritative chunk snapshots. Generated chunks are
disposable caches of that field, not canonical world state. A request for one LOD creates exactly
that chunk and never materializes descendants.

LOD15 contains the topology field. LOD12 adds a bounded continuous noise band, LOD9 adds a smaller
band on top of LOD12, then LOD6, LOD3, and LOD0 repeat the pattern. Each band is introduced linearly
over the three LOD steps leading to its checkpoint: for example, LOD14 and LOD13 sample the LOD12
band at one-third and two-thirds strength before LOD12 reaches full strength. Chunks evaluate these
continuous bands directly at their own world-space lattice positions; intermediate chunks never
depend on materialized checkpoint chunks. Each checkpoint uses two continuous noise octaves,
visibly shaping the surface while retaining its large-scale silhouette.

Each surface chunk stores an (N+1)^3 signed-distance vertex lattice for its N^3 mesh cells, where
N is the fixed chunk size, 32. Gameplay density is separate: an N^3 cell-centred volume-fraction
approximation derived from the eight surrounding signed samples. Chunks classified as uniformly
open or solid store only that classification.

Two CPU mesh algorithms are available. The current default is **cubic**: surface-classified chunks
emit axis-aligned faces from cell density without consulting neighbors, including walls at chunk
edges. Uniform empty/solid chunks produce no mesh.
**F5** switches between cubic and smooth algorithms and streams replacement meshes. In smooth
mode, marching tetrahedra transforms signed-distance samples into a rendered mesh. Same-LOD borders
share identical global lattice positions. At a mixed-LOD face, the fine mesh samples the coarse face's
piecewise-linear field, so both sides agree on the boundary zero crossing. Edge and corner contacts
choose the coarsest incident field canonically, removing the ambiguity where several LODs meet.
The face constraint fades smoothly over four fine cells instead of producing a one-cell ridge. Its
coarse field is continued with the boundary cell's one-sided normal derivative, so the blend keeps
the incoming surface slope instead of extruding a flat shelf that can form humps or closed holes.
Transition geometry stays inside its owning chunk; there are no overlapping face skirts.

LOD0 terrain collision meshes are planned. The Jolt wrapper has static triangle-mesh APIs, but the
terrain renderer/loader does not currently install terrain colliders. `sample_open_space` currently
compares a signed-distance sample at the query center against the radius; it does not query cached
coarse chunks or perform a full volume/collision test. Coarse-first gameplay space queries remain
a design goal, not a wired simulation feature.

Sparse sphere CSG edits change canonical terrain on the authority. Its cache freshness checks use
sphere/chunk overlap; replicas conservatively invalidate chunks touching the edit-bounds box. Cached
old data remains available until replaced. `world::extract_sphere` runs on the server and returns
an approximate pre-edit solid volume in cubic metres. It does not calculate extracted mass or
update an inventory; a future material system could convert volume to mass using bulk density.
In the spectator demo, left click requests extraction in a 3m-radius sphere eight metres ahead;
middle click requests adding solid in the same sphere.
F4 toggles terrain debug coloring through two complete rainbow cycles from LOD0 to LOD15; retained
active-cover chunks are colored too, making any accidental overlap directly visible.

### Generation meta
Generation metadata is immutable topology acceleration: deterministic junctions and links plus a
BVH cached per LOD15 root. It can always be discarded and regenerated from the seed. Terraform
commands are indexed by intersecting root but remain separate authority-owned persistent state.
Replica edit bounds are indexed separately and gate local generation; they are not executable CSG.
Chunk workers take immutable snapshots, compute outside world locks, and publish only if their
edit revision remains current.

Deterministically generated terrain data use a common `generate_*` factory shape with immutable
results. Keyed results use `deterministic_generation_cache`, which runs different keys concurrently
but lets identical requests share one in-progress result. The reused data is:

- root topology and its BVH, keyed by world seed and LOD15 root;
- transient chunk builds, keyed by chunk id and captured edit revision, before publication to the
  world's durable chunk cache;
- chunk-local value-noise lattice blocks, generated once per active octave and reused across all
  33x33x33 SDF samples without entering a global cache.

Terrain attention schedules cold LOD15 root topology as independent prerequisite jobs and admits a
chunk only after observing that its root data is ready without blocking. Root and chunk work use
separate bounded admission windows sized from the worker count (with a 64-job minimum), and their
queued and running phases are tracked separately so obsolete queued work can be discarded while
active work continues to count against admission. There is no fixed per-update submission throttle.

Each `game_state` instance owns a terrain world, loading requests, scheduling, and a chunk cache
(`gameplay/terrain.hpp`). Authority and client replica are separate instances, including in New Game.
The running client registers its camera interest in its own replica's `world_partition`. That local
partition generates only unedited chunks and selects covers; the session requests missing edited
chunks from the authority. The host's network snapshot jobs calculate those requested chunks in its
own world, sharing its cache across peers. Camera POIs and full interest covers are not replicated.

The `world_partition` API can maintain several independent interest handles, each with POIs, desired
leaves, and a data-ready fallback cover. It unions requests within that one world/partition; the
union is not a visual cover. Removing one interest preserves demand from the other interests in
that partition. This is not one shared camera-interest union across remote clients. Registration,
updates, release, and loader servicing run on the owning thread.

There is no automatic chunk/topology eviction policy. Published chunks stay in their owning world;
root topology stays in a process-wide keyed cache. Transient in-progress chunk entries are removed
after publication, and immutable snapshots can outlive their lookup entries.

The client publishes its camera position through its interest handle before loading is serviced.
Fixed gameplay ticks do not read the camera or run the loader. Loading runs once after catch-up ticks,
including on iterations with no fixed tick. Unchanged POIs retain their selections and priority order;
job completions, chunk publications, and edits wake loading without requiring camera movement. A
settled loader returns without scanning the generated cache.

Each interest selects octree leaves in axis-aligned cubic distance bands around its points of
interest, keeping face-, edge-, and corner-touching leaves within one LOD. It also requests their
small ancestor closure, coarsest first. A data-ready parent stays available until every child subtree
can replace it; this says nothing about GPU readiness. `client_state` owns its terrain render manager,
CPU mesh jobs, uploads, and visible cover. Mesh workers consume immutable versioned chunk snapshots
and never generate or mutate gameplay terrain. The renderer keeps the old GPU-ready cover until every replacement mesh
is ready, then switches parent/child geometry in small atomic octree transactions. It advances only
one octree level per transaction, so fine terrain does not wait for an entire LOD15 root. Replacement
meshes remain off-scene while staging. Face-, edge-, and corner-touching transactions switch
together, and mixed-LOD meshes linked by a coarse-boundary dependency commit in the same frame.
Retired scene records are hidden immediately even though their destruction is deferred for
frames-in-flight safety. Bounded in-flight work and retained generation results preserve useful
progress across POI changes; they do not guarantee immediate fine terrain at every moving viewpoint.

A single client preparation job builds cover/dependency transactions from immutable snapshots.
Ancestor closures, unaffected mesh plans, and replacement groups are cached across preparations;
unchanged frames do no cover reconstruction. Completed meshes wake only their affected connected
transaction. Preparations from a slightly older camera revision remain useful for the same consumer,
so moving every frame does not starve streaming. Old prepared maps are also released on workers.
Session task groups finish callbacks before the client/game state is destroyed.

`terrain_render_manager::set_work_limits` controls a cooperative main-thread deadline (2 ms by
default), completions (16), mesh submissions (16), atomic commits (64), and uniform empty stages (256)
per update. Uniform chunks stage immediately without mesh jobs or borrowed boundary plans. The old
visible cover remains until all members and exact coarse dependencies of a connected replacement
are ready. A connected commit is indivisible and may finish beyond the deadline; the next component
waits until another frame. A zero time budget pauses streaming work.

Smooth extraction emits indexed triangles directly, reusing the seven tetrahedral lattice edge
types in two rolling planes and sharing exact-zero lattice vertices across incident edges. It
avoids triangle soup, per-vertex hash allocations, and a production weld pass. Reference extraction
is retained for display-free geometry/topology checks.

The world format uses exactly **32 cells per chunk axis**. At LOD0, cells are 0.25 metres
and chunks span eight metres. LOD distances and interest-root coverage derive from that chunk
size. There is no 16-cell build option or size-comparison pipeline. Changing chunk size in future
is a world-generation/format change and must update build compatibility deliberately.

## Rendering

The primary deferred pipeline uses bindless material texture arrays with a shared sampler. Renderer handles and descriptor-array indices are process-local residency state, not persistent asset IDs.

### Shader compilation
Use HLSL, compile to SPIR-V in runtime. Ship the DXC library with the application.

### rendered_window
A package of a window and a swapchain.

### render_scene

A GPU-free collection of CPU render-object records, separated by pipeline and referenced through
generation-checked handles. The scene stores high-precision object anchors but has no single origin:
each submission supplies its own `render_origin_world`, `render_to_clip`, and camera position in
that render-local frame. The scene data model can be reused with different origins, but the active
renderer currently submits one window/swapchain view at a time.

### gpu_render_view

Owns shadow, G-buffer, and temporary post-process images, but not the final render target. The
renderer currently creates a separate instance for each frame-in-flight slot (two slots by default).

The intended design allows caller-selected views and final targets for composition, such as an
inventory preview. `render_submit_desc` declares `p_view`, `color_targets`, and `depth_target`, but
`renderer::render_submit` currently ignores them and uses its own frame-slot resources and the
window swapchain. Custom targets, scene stacking through these fields, and resource sharing between
views are not implemented; the intended compositing design is retained in the [audit](audit.md).

### pipeline_primary

The active deferred path renders cascaded shadow maps, a geometry G-buffer, and a fullscreen
resolve combining material sampling, lighting, and fog. CPU terrain meshing is a separate subsystem.
The G-buffer stores the shading kind
and material slot plus interpolated surface attributes. Mesh-local AABBs are transformed and
frustum-culled per view before drawing.

Mesh upload can also go through a thread-safe producer queue (`renderer::queue_primary_mesh_upload`)
instead of the blocking call: CPU mesh arrays are prepared off-thread and uploaded on a later render
tick in priority order (larger priority first, FIFO among equal priorities). Vulkan work stays
render-thread-only. A per-frame byte budget (8 MiB) and cooperative CPU time budget (1 ms) limit
upload work per tick. `set_primary_mesh_upload_time_budget` changes the time allowance; zero pauses
uploads. A first indivisible upload may exceed either budget so it cannot starve; a separate configurable backlog limit (256 MiB by default)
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

## Input

### input_state
GLFW callbacks update keyboard/mouse state as events arrive. The application clears frame edges
with `new_frame()` before `poll_events()`, then gameplay/UI read down/pressed/released flags, cursor
position, and accumulated scroll once that frame. Focus loss clears held input. This is frame-based
consumption of callback-collected state, not repeated GLFW key polling.

### ui_action_map
Named UI actions (confirm, cancel, focus next/previous) bound to keys/mouse buttons, so UI code queries "was this action pressed" instead of hardcoding raw key codes. Not a general rebinding system.

## UI

A DOM-style box-layout tree, screen-space, rendered through the existing simple/forward pipeline.

### dom_tree / dom_node
Nodes are box or text. Hover/press/focus flags survive full layout recomputation while the same
nodes exist. For click, hover, drag, and key handlers, dispatch resolves one nearest eligible node
or ancestor; it does not deliver an event to every ancestor like a full browser DOM propagation
path. Drag keeps its resolved press-time target until release. Interaction drops cached handles
when the tree pointer changes; callers clearing/rebuilding the same tree object must reset the
interaction explicitly.

### dom_layout
Two-pass layout: width flows top-down (fixed, fill-parent, or flex-grow/flex-shrink for row children), height flows bottom-up (text wraps against its resolved width; a box sums or maxes its children depending on stack direction). Always a full recompute, never incremental — not needed at this engine's UI scale.

### dom_interaction
Hit-tests the pointer once per update for hover/click/drag. Keyboard events target the focused
node; Tab/Shift+Tab traverse focusable nodes. A single capture listener can hear confirm-button
state and the hit result before normal dispatch, independent of where the pointer landed. The
listener itself does not suppress subsequent dispatch. The profiler's modal input gate is handled
separately by the application.

## Diagnostics

Logging and profiling share a per-thread index but have different synchronization. Logging writes
to each thread's own file. Profiling has per-thread scope/event buffers guarded by a mutex and a
shared controller for registration and global capture controls. Marker entry/exit takes the buffer
mutex even while recording is disabled, because the active marked stack is retained for a later
start. Neither profiling nor first-use log setup is a lock-free/zero-allocation guarantee.

### Perf

Profiling starts disabled. **F6** starts one global capture in either the menu or gameplay;
**F7** stops it, opens the native timeline, and writes reports to the configured log directory. **F8**
opens/closes the timeline independently. Starting an active capture is
an idempotent no-op; stopping an inactive capture writes nothing. Application shutdown and exception
unwinding close/join client mesh and replica-loading jobs, then stop the active capture. The local
server session is destroyed later, joining its snapshot jobs after that stop; complete shutdown
coverage of local-server work is an outstanding ordering issue described in the [audit](audit.md).
The F3 overlay shows recording status. There are no automatic per-thread trace dumps.

The native timeline (`perf/timeline.hpp`) displays an immutable snapshot of the last stopped capture
inside the game/menu, using the existing batched UI renderer and font atlas. It does not parse the
exported JSON or inspect live worker buffers. Old snapshots remain valid while a new capture reuses
producer buffers; inspection also works when file export fails.

- Wheel over the graph zooms around the cursor's time. Drag pans horizontally and vertically.
- Shift+wheel, wheel over thread labels, or the right scrollbar scrolls through thread lanes.
- Click a bar to retain its source location, inclusive/self time, context/task ids, and chunk data.
- **Depth − / + / All** changes the number of marked CPU stack levels displayed per thread, counting
  the outermost scope as level one. The default is All. GPU/queue rows, captured events, exports, and
  self times are unaffected; deeper CPU levels remain available by increasing the limit.
- Click a thread label to collapse/expand its lane. **C**, **G**, and **Q** toggle CPU, GPU, and queue
  lanes; queue lanes start hidden. GPU/async overlaps get separate rows, outside the CPU scope stack.
- **Home** fits the capture; **F8** or **Esc** closes the inspector. The toolbar provides record/stop,
  fit, lane filters, and close buttons. **F6** starts a new capture and hides the inspector.

The inspector consumes game/menu input while visible, including its closing frame. Camera mouse
history is maintained so closing it does not cause a look-direction jump; simulation and loading
continue normally. Input callbacks convert cursor coordinates to framebuffer pixels once; the
application passes that input directly to the timeline, whose hit tests use the same coordinates.
Events are indexed by nesting row and time. Drawing skips offscreen rows and scopes already covered
by a pixel; it reuses lane geometry until the view, filters, or lane layout changes. The footer counts
pixel-merged scopes. Zooming in reveals their individual intervals; capture data is unchanged.
Visible bars and readable labels have no fixed count cap. The renderer retains CPU batch storage
between frames and sizes each frame slot's upload buffer to fit all geometry, growing it only after
that slot's GPU fence completes. Native 16-pixel font sizes
preserve the bitmap atlas's one-pixel strokes. Small windows use a compact fallback.
The renderer waits for a frame slot's fence before exposing its writable UI upload ring, so drawing
the inspector cannot overwrite UI vertices still in use by the GPU's previous submission.
To profile the inspector itself, start a new capture with **F6**, reopen the previous snapshot with
**F8**, interact with it, and stop with **F7**. The marked paths `profiler:timeline_update`,
`profiler:timeline_lanes`, and `ui:submit` separate timeline updates, lane rebuilds, and UI preparation/upload.

`perf/capture.hpp` exposes `start_perf_capture(options)`, `stop_perf_capture()`, and
`active_perf_capture_id()` for other callers, including headless tools. Stop returns paths and
success/loss counts. Report basenames are
`perf_capture_<pid>_<launch_us>_<capture_ms>_<id>`:

- `.json`: one combined Chrome Trace Event Format timeline, suitable for Perfetto UI.
- `.csv`: accumulated marked paths across all threads, sorted by descending self time.
- `.threads.csv`: the same measurements separated by thread.

Tables contain kind, execution context, thread count, source location, calls, clipped calls,
self/inclusive elapsed milliseconds, mean/max call duration, distinct execution units, and self
milliseconds per unit. Paths are identified by the source location and label at **every** marked
ancestor, so repeated labels do not collapse unrelated callers. CSV strings and trace metadata are
escaped, including Windows paths, quotes, and control characters. Filter `kind=cpu` for computation
paths, `wait` for marked blocking calls, and `task_queue` for submission-to-start latency. Durations
are wall-clock elapsed time, including preemption, rather than measured CPU cycles. Worker totals
can exceed capture duration because workers run concurrently. Parent inclusive totals overlap
children; self time subtracts only direct marked children on that same thread.

CPU markers use only `std::source_location` at the marking call site. `perf_zone_cpu zone;` uses
the function name; `perf_zone_cpu zone("label");` supplies a stable literal label. The CPU stack
contains only explicit markers. There is no native stack capture or symbol resolution; cpptrace
remains confined to exception/termination diagnostics. Mark whole phases, not individual cells.
Chunk coordinates, LOD, revision, and task metadata propagate to nested phases unless overridden.

`perf_execution_scope` maintains a scoped thread-local context (`frame`, `tick`, `async_task`, or
`other`) and restores the previous context on exit, including exceptions. Worker submissions carry
stable task names, source sites, unique task ids, priority, submission time/thread, and originating
execution context. The worker records queue latency on separate async tracks and task execution on
its CPU track. Queue spans are emitted when a task starts; pending tasks that never start during the
capture have no queue span. Cross-thread task flow links preserve causality without inventing synchronous stack
frames. Tick work keeps its enclosing frame id; async work keeps its originating frame/tick ids.

A short per-thread mutex protects the active marked stack and event buffer. Only first thread
registration and global controls use the controller lock; thread naming also takes its buffer lock.
Start adopts scopes already running on other threads; stop snapshots open scopes immediately
without waiting for them to finish. Boundary
scopes are clipped and labeled, and mean/max values for them describe only the observed interval.
A restart adopts still-running scopes into the new session without carrying previous events over.
Worker buffers survive thread exit until their current session is exported. The default capacity is
16,384 events per thread, configurable through `perf_capture_options`. Once full, new events are
dropped while existing events still close correctly. Reports expose dropped counts and mark partial
aggregate rows `truncated`; missing children can inflate a partial row's reported self time.

GPU timestamp queries record only for captured frames. Results carry their submitting session and
frame context, are exported on separate GPU lanes, and cannot leak into a later capture. GPU/CPU
alignment remains an approximation based on readback time. GPU submissions whose results have not
been read back at stop are absent; stopping does not introduce a device-idle wait to collect them.

Run the display-free profiler regression and serialization checks with:

```sh
python tests/profiler_capture.py
```

This also checks native timeline navigation, stable GPU row layout, clipping, modal input reset,
snapshot isolation, UTF-8 labels, and the real atlas/UI batch path without a Vulkan device. It writes
`build/artifacts/test-output/profiler_checks/perf_timeline_preview.ppm`, a software layout preview from those same batches.
It also checks 4,500 visible bars and labels, complete canvas batches exceeding the initial 4 MiB
upload capacity, and pixel-based queries over 200,001 events. `perf_timeline_benchmark.csv` in the same
output directory records average CPU timeline-update times for hover and pan; it excludes GPU rendering
and UI batch upload. The display-free check does not validate live Vulkan buffer growth.
`build/artifacts/retrodrive_client_tests.exe --timeline` runs the timeline checks directly. Test environment
variables are supported by the test executable, not the production client.

For a real terrain/meshing self-check capture without opening a window, run `build/artifacts/retrodrive_client_tests.exe` with
`RETRODRIVE_PROFILE_TERRAIN_SELFCHECK=1`. This enables 65,536 events per thread and prints the three report paths. `RETRODRIVE_TERRAIN_SELFCHECK=1` continues to run without enabling
recording. Profiling overhead is included in timings measured while recording.

For a focused CPU mesh benchmark, run `build/artifacts/retrodrive_client_tests.exe` with
`RETRODRIVE_TERRAIN_MESH_BENCHMARK=1`. It generates fixed LOD11 through LOD14 world regions before timing,
then repeats cubic/smooth conversion, including mixed-LOD contacts. Each fixed region is one
32-cell chunk. CSV output separates per-job
latency from aggregate region work and geometry counts. Parallel runs process 64 reference regions
with one, four, and up to 32 workers. Generation, GPU uploads, and renderer bookkeeping are excluded.
`terrain_mesh_regions.csv` and profiler stage reports are written under
`build/artifacts/test-output/terrain_mesh_benchmark` by default. Pass `--output-directory` to the
test executable to choose another diagnostic root while keeping cwd at `build/artifacts`.
These isolated timings do not measure game FPS.

Run the terrain correctness checks and the mesh benchmark with:

```sh
python tests/terrain_performance.py
```

This writes diagnostics under `build/artifacts/test-output/terrain_performance`, without changing
the world format or build configuration. It checks generation, cover/LOD balance, negative-boundary
root extent, indexed-vs-reference surface positions, exact-zero cuts, normals/manifold topology,
mixed-LOD seams, atomic budgeted refine/coarsen, stationary cache reuse, moving interests, stale
consumers, failed upload admission, and zero budgets. Payload memory figures exclude maps, scheduler
records, and GPU allocations.

Smooth markers separate `mesh_sample_field`, `mesh_polygonize`, `mesh_finalize`, and `mesh_pack`.
`prepare_task`/`prepare_streaming` contain worker cover selection, plan invalidation, and graph assembly;
main-thread markers show snapshot admission, completions, and commits separately. `mesh_weld_reference`
appears only in correctness checks of the old extraction path.

### Log
Messages use a fixed 8,192-byte stack buffer, truncating overlong lines, and each write calls
`fflush`. Sink/path/run-ID initialization can allocate or fail; failed logging becomes a no-op.
This aims to preserve messages across an ordinary process crash, not to provide power-loss durability
or an OS-level `fsync` guarantee.

Log files use `process_<pid>_<launch_us>_thread_<n>.log`, with launch time in epoch microseconds.
Profiler filenames carry the same process/run identifier plus capture time and capture ID. Processes
can share a log directory without overwriting one another; separate `--path-logs` directories still
make server/client roles easier to browse.
