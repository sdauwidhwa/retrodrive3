# RetroDrive

Game targeting Linux and Windows, built natively on each system.

- vulkan 1.4
- Vulkan Memory Allocator (buffers are ranges of a few large memory blocks)
- GLFW
- GLM
- DXC (lib shipped with application, compile to SPIR-V at runtime)
- Jolt Physics
- WebAssembly scripting through Wasmtime (runtime built, scripts planned, see [game_data.md](game_data.md#scripting-with-webassembly))
- WebAssembly controllers for player vessels and buildings (planned, see [game_data.md](game_data.md))

This file describes the current implementation, with future work labeled explicitly. [Styles](code_style.md) contains coding preferences; it does not claim uniform conformance. [Narratives](narratives.md) is fictional worldbuilding, not a list of shipped gameplay systems.

## Executable source tags

The combined `client` includes simulation and presentation. The dedicated `server` uses the shared and headless sources. [Python build discovery](build_system.md) selects translation units by target, platform, and build type. Client code lives under `src/target-client`. Executable entry points live under `src/target-runtime`.

Use **Run Build Task** in VS Code or the terminal commands in the [build guide](build_system.md).

Each CMake build writes binaries, symbols and shared libraries to its own `<binary directory>/artifacts/<configuration>` directory. With the `game` preset this is `build/game/artifacts/RelWithDebInfo`. The build copies no game content. By default the executable looks for shaders, assets and data patches beside itself, where only a release package puts them. Development runs point the environment variables `RETRODRIVE_PATH_SHADERS`, `RETRODRIVE_PATH_ASSETS` and `RETRODRIVE_PATH_DATA` at the checkout (see [Paths](#paths)), so the game data editor saves into the checkout. Relative paths use the caller's working directory.

The game build requires Python 3.10+, CMake 3.24+, a C++23 toolchain, Vulkan 1.4, and DXC.

`client build-id` and `server build-id` print the same compatibility ID for the same sources on every platform and configuration; [build_system.md](build_system.md#build-id) says what it hashes. Windows and Linux builds also compute the same simulation bits ([simulation.md](simulation.md#deterministic-math)). The build ID is the only compatibility ID: there is no separate protocol, save-format, world-generation or chunk-size version. The TCP handshake and server player registration reject a mismatched build ID before assigning a player ID. Chunk size is a source constant, so changing it changes the build ID.

Both executables support `headless-simulate <ticks>` for a finite simulation smoke run without a window/device. It does not listen on a network socket or request terrain. Everything drifts at 3 km/s, so the physics origin must follow. Vessel 1 thrusts and spins with a character walker and a loose cargo crate on its deck, and vessels 2 and 3 collide. The run prints a state hash, how far the walker and the crate slid on the deck, and save round trip checks, once per carry model (see [Carry models](simulation.md#carry-models)); the first block is the reference hash. It also prints an environment profile (gravity and air from about 1 km below a link surface to 5 km above it) and an airship check: a hull-and-propeller vessel with a helm built with the builder's snapping, upright 300 m above a surface, run for 2 s at full throttle unmanned, with a character on a propeller's seat, and so manned from 20 m/s, where the propeller pushes less. A helm check has a character at that airship's helm raise the throttle, which stays, and hold pitch, which returns to zero. A buoyancy check starts the airship at the gas temperature that carries it and runs it 10 s with the burner off and with a character on the burner at full buoyancy, then heats gas from the air's temperature. A drag check coasts the airship, carried by its gas, from 15 m/s while it turns, and flies it a minute at full throttle with both propellers and the burner manned, the burner at the buoyancy that holds the gas's temperature. A control surface check flies it at 10 m/s with characters at the helm, on the rudder and on an elevator, for 3 s hands off, holding yaw and holding pitch. A faction check has two players' factions use that airship's seat under each stance, invite, join and leave, hit the PVP rule and the player character limit, and round-trip the roster through a save; it also checks identity proofs and lists the seeded NPC factions' monoliths. A host status check queries a server listening on a loopback port, then a closed port. A carry check drops a character into a hall of two hull sections, jumps it in place for 5 s, and walks it out of the open end, printing how fast the hall moves afterwards under each carry model. A compartment check carries characters on both sides of a turning hinge, each with its own floor as down, and none outside a wall. A hinge seat check has a character on a hinged corridor's Hinge lever hold its Turn axis for a second, turning the hinge target 30°. A construction check, without free construction, has a character in space place a small crate: refused 30 m away and with nothing to pay, placed from one stored in its backpack, keeping the 2 coal stored in it, then built from 6 shards; a 3 m corridor takes its recipe's count for 1 m grown by mass and one shard fewer is refused; a crate welded onto the first takes 6 shards and a second weld with none is refused; crafting the corridor's recipe is refused. A crafting check has a character with a backpack and white metal shards craft a small crate without building tools (refused), a tool kit by hand, which lands in the backpack, then small crates with it, which land in a cargo crate within reach, until the shards run out; the crates survive a save. It then crafts a stone shovel from stone, fiber and a stick (a pickaxe is refused for want of stone), checks that empty hands take loose stones and nothing else and that a shovel in the backpack's Main cannot be held, smelts shards at a loose furnace until the ore runs out, and crafts a crude spear. A crafting machine check stages 7 shards in a lathe: crafting its recipe by hand and choosing the press's are refused, it does nothing unmanned or with its crank still, cranking it makes bearings until the shards run out, a save keeps the work done, and a tool kit may not be crafted from what it holds. A windmill check has a windmill drive an excavator beside a deposit for 40 s, equally after a save halfway, then removes it while it turns, and compares a crate lying on the ground, which the wind leaves alone, with a falling one, which it carries along. A holding check gives a character a belt with two belt holsters and a pouch, a backpack and tools: a spear is refused in a belt holster and a pickaxe in the pockets; it takes tools in hand through the grip rules, refused for a spear in the backpack's Main and a shovel in the off hand, checks what extraction works with in the main hand, lets go of a pickaxe stowed in the backpack, keeps the off hand through a save, and finds the hands busy while it carries a basket until it drops it, then sets a basket down and throws another at the top speed, which lands farther, and has a faster throw refused. A deposit check takes loose stones by hand, 9 of them into a basket dropped beside the character, and runs a core drill. A tree snapping check stands a character beside the trunk nearest a link surface with a basket dropped beside it: gathering stops at once while it holds the hand extractor, then with bare hands it snaps sticks and fiber in turn and stops when the character moves, and again until its pockets and the basket are full, when it stops by itself; the snapped count survives a save. The tree felling check gives the character a stone axe in a belt holster beside the same tree: it fells the tree, which topples, then, set down beside the fallen trunk through a saved checkpoint, cuts up the crown and trunk, whose yields go to the pockets and then piles; the felled flag and a part's damage survive a save. An attach check attaches a floating crate of coal to a spinning frame, refuses attaching what is gone or has several parts and detaching what holds the rest together, detaches the crate at the frame's speed there, and starts a crate in a hull section at the hull's speed. A loose item check, on a link surface, has a character drop 4 and then 3 stones from its backpack, a small crate holding 2 more and the backpack with the rest, under each Dropped items rule, and pick everything up again; then 700 stones dropped one per item fall into a heap, and the check times the ticks before and after. The character action state check steps the vanilla states through walking, extracting, floating, a seat and back, and refuses a parent loop and conditions on a region. A chat check connects two TCP clients to a listening server: a player's line and a server broadcast reach both, joins are announced, a second line within half a second is refused, and empty text is never sent. A script check puts the SDK examples in a data patch that asks for `read_factions` for its `factions`, and in a saved world's `server_scripts/` folder, and runs them through chat: creating the world grants the data patch's request, `/` lists the commands, `/hello` runs both helloes, each broadcasting the caller's profile and arguments, the world's `/factions` is refused until `permissions.json` grants it and answers after the world loads again, and an unknown name is answered. Equal tick counts must print equal hashes on every run, from both executables and on both platforms. Game executable examples below use `build/game/artifacts/RelWithDebInfo` as the shell working directory and read game data from the checkout; headless subcommands need only `RETRODRIVE_PATH_DATA`. Run CMake from the repository root:

```sh
export RETRODRIVE_PATH_DATA=../../../../data
./client.exe headless-simulate 60
./server.exe headless-simulate 60
```

## Process arguments

The client and the headless server share one parser (`runtime/launch.cpp`), which turns the arguments into one `launch_command` per subcommand, and one dispatcher (`run_launch` in `target-runtime/main.cpp`), so every subcommand and option has identical syntax, validation and meaning in both. The first argument names a subcommand and options follow it. The executables differ only where the client opens presentation: with no subcommand the client opens the menu, where `server` explains that this needs a client build; `load-game` plays the slot in the client and only validates it in `server`; `multiplayer-join` enters the game in the client and joins as a console observer in `server`. The console loops of `headless-server` and the observer are in `runtime/headless.cpp`, the `headless-simulate` checks in `runtime/headless_simulate.cpp`. `help` lists the interface.

```
help
build-id
create-saved-game <path>              [--data-patch <id>]...
load-game <path>
multiplayer-join <host>:<port>        [--player-profile <name>]
headless-server <port> <save_path>    [--data-patch <id>]... [--dev-wipe-incompatible-version-save]
headless-simulate <ticks>
```

`--perf-capture` works with every subcommand (see [Perf](#perf)). Option values may be written `--name value` or `--name=value`; a value beginning with `--` needs the equals form. An unknown subcommand or option, a missing value, and an option given to a subcommand that does not take it are errors. Syntax and values are checked before dispatch; resources and connections are resolved later. `help` and `build-id` do not initialize logging or create directories.

For example, either executable hosts the same server:

```sh
export RETRODRIVE_PATH_DATA=../../../../data RETRODRIVE_PATH_LOGS=../../logs/host
./client.exe headless-server 7777 ../../saved_game/default
./server.exe headless-server 7777 ../../saved_game/default
```

### Paths

Directories come from environment variables, not arguments: a packaged game needs none of them, and a development setup sets them once (the VS Code launch configurations written by `scripts/generate_vscode_launch_config.py` do). A variable may list several directories, separated by `;`, or on Linux also by `:` as in `PATH` (on Windows `:` belongs to drive letters); empty entries are skipped. An unset variable takes the default below; nothing is inferred from the directory layout, which differs between a checkout and a release package.

| Variable | Current behavior |
| --- | --- |
| `RETRODRIVE_PATH_ASSETS` | The client searches the directories for its required font atlas. The default is the packaged `assets` directory beside the executable; development runs set the checkout's `assets`. |
| `RETRODRIVE_PATH_DATA` | Directories holding data patches. A game loads each of its data patches from the first directory that has it, when the game is created, loaded or joined. The default is the packaged `data` directory beside the executable; development runs set the checkout's `data`, where the game data editor then saves. See [game_data.md](game_data.md). |
| `RETRODRIVE_PATH_SHADERS` | The client searches the directories for `simple_object.vert.hlsl`, then uses that source directory for its pipelines. The default is the packaged `shaders` directory beside the executable; development runs set the checkout's `src/target-client/graphics/shaders`. |
| `RETRODRIVE_PATH_LOGS` | The first directory holds logs and production profiler reports. The default is `cwd/logs`. |
| `RETRODRIVE_PATH_CONFIG` | The first directory holds the client key, `client_identity.key`, used on every server (see [Identity and factions](#identity-and-factions)), the settings and `saved_remote_hosts.json`. The default is `cwd/config`. |
| `RETRODRIVE_PATH_SAVED_GAME` | Root for menu-created world slots. The default is `cwd/saved_game`. Subcommands take their own explicit save paths. |
| `RETRODRIVE_PATH_CACHE` | The first directory keeps data patches downloaded when joining a game, by content hash. The default is `cwd/cache`. See [game_data.md](game_data.md#current-state). |

The renderer reads HLSL sources and compiles them with DXC at startup. The release packager copies those sources to `shaders/`; the build does not. Headless subcommands read only the data directories.

### Create a saved game

`create-saved-game <path>` creates a saved world and exits. The path must be a new directory. `--data-patch <id>` (repeatable) loads the data patch after the root, in the order given; it works the same with `headless-server` for a world created there. A saved world keeps its own data patches; the server warns when `--data-patch` asks for others.

### Load a saved game

`load-game <path>` opens the exact slot in single-player in the client. The headless executable validates and loads it, then exits.

### Join a server

`multiplayer-join <host>:<port>` connects using IPv4 or a DNS name, validates the build/chunk handshake, proves the client key, and enters the game. `--player-profile` names the player profile to join as, 1 to 32 bytes of UTF-8 without control characters, `default` when left out. The client's [Multiplayer window](#menu) does the same from the menu. The headless executable performs the same handshake and stays connected as a console observer. DNS resolution is synchronous, outside the retry deadline, and a DNS error fails immediately. After resolution, transient initial TCP failures (such as refusal, timeout, or an unreachable host) are retried after a 250 ms delay, for up to 30 seconds, rotating through the resolved IPv4 addresses. Other socket/setup errors fail immediately. Each pending attempt has a three-second limit. Once TCP connects, a separate ten-second build-handshake timeout starts. Established-session disconnects are reported without automatic reconnect or command replay.

### Host a server

`headless-server <port> <save_path>` listens on all IPv4 interfaces at TCP port 1..65535 and runs authority ticks at the world's tick rate (60 per second by default). Both executables use the same server code and worker snapshot generation. Ctrl+C stops and saves.

## Application flow
### Menu

The menu fills the screen (`ui/menu_screen`): navigation on the left, the chosen page on the right. The main menu offers New World, Load World, Multiplayer, Game Data Editor, Settings and Quit. In game, **F10** or the HUD's **Menu** button opens it with Resume, Save (for a saved local world), Settings, Main menu and Quit, and a **Pause while open** toggle: while it is on, a local world stops ticking whenever the menu is open. A joined world never pauses. The world shows through the in-game menu, while the HUD and the game's windows are hidden until it closes; they come back as they were. Esc closes the menu in game and the page in the main menu. Settings replaces the navigation with its sections below Back. The game data editor fills the screen once its data patches are open; its Menu button and Esc return to the menu with them still open.

**New World** and **Load World** show a page (`ui/world_menu_page`) with every world option (`world_options` in `world_checkpoint`):

| Option | New World | Load World |
|---|---|---|
| Terrain seed | Typed in hexadecimal, Default (`C0FFEE1234`) or Random | Read-only |
| Carry model (see [Carry models](simulation.md#carry-models)) | One of two | Read-only |
| Data patches | Load, Up and Down per data patch found in the data directories; the root always loads first. The chosen order is compiled on every change, and Create stays disabled while it fails | Read-only |
| Debug free camera | Allowed or not; off by default. For testing: a free camera that builds anywhere, creates vessels, characters and items at the camera, and digs and fills terrain | Can change before loading |
| Piloting | Allowed or not | Can change before loading |
| Player versus player | Allowed or not; off by default | Can change before loading |
| Free construction | Building takes no materials; off by default ([construction.md](construction.md#building-from-materials)) | Can change before loading |
| Dropped items | Piles, one object per stack, or one per item ([inventory.md](inventory.md#loose-items)) | Can change before loading |
| Player characters per player (`limit_count_player_character_base`) | Typed; 3 by default | Can change before loading |
| Name | Typed; may stay empty | Can change before loading |
| Engine settings: tick rate | Typed; 30 to 240 per second, 60 by default | Read-only |
| Engine settings: vessel and character limits, parts and connections per vessel, grouping interval, merge and split margins | Typed; 4096, 64, 64, 256, 20 ticks, 4 m and 32 m by default | Can change before loading |

Engine settings sit in their own section with a warning: they trade performance and simulation behaviour, not gameplay balance. Gameplay values such as character movement and reach, actor masses and work rates are game data instead ([game_data.md](game_data.md)).

New World creates a slot named `world-<microseconds>` under the save root; the name is kept inside the checkpoint as UTF-8, never in a file name. Load World lists the `world-` slots there, newest first, by name (or creation time when unnamed) and play time. It reads each checkpoint for its options and contents (`server_session::inspect_world`). A slot this build cannot read, such as one saved by another build, shows why and cannot be loaded. The allowed modes and name chosen when loading are saved with the world. Enter in a field creates or loads. Use `load-game <directory>` to open any slot. The local authority autosaves every 15 seconds and on normal exit. **F11** saves immediately.

**Game Data Editor** opens the [game data editor](game_data.md#editor-built). It first asks which data patches to load, in which order, and which of them to edit. Its Test button starts an unsaved local world with the open data patches.

**Multiplayer** shows a server list (`ui/multiplayer_menu_page`): direct connect first, then the saved remote hosts. Each has an address and the player profile to join as (empty means `default`); a saved host also has a name. Add host, Delete host and edits, direct connect's included, are kept in `<config>/saved_remote_hosts.json`, written when the page is left or a join starts. When the page opens and on Refresh, every entry with a valid address is asked for its status (`network/host_status_query`): the list shows players online and latency, Different build, or No answer, and the selected entry shows the world name, players online, latency and whether the build matches. Join connects in the background while the menu keeps drawing; the footer shows the attempt with Cancel, and a refusal or failure stays there. Enter in a field joins. The host owns the save.

In game, **Main menu** in the menu saves a saved world, closes the session and returns to the main menu.

### In game
The main thread pumps its session on every pass of its loop (see [Render thread](#render-thread)). A local world advances the local server on fixed ticks; a remote client never ticks an authority. Terrain loading generates the replica's unedited base from the agreed seed. Client mesh workers and GPU uploads consume the resulting cached terrain data. F3 displays the server-assigned player, latest received terrain revision and carry model, the gravity and air at the camera, and the terrain generation factors at the camera (see [Generation readout](#generation-readout)). The host sends `player_game_control_mode_allowed` in the welcome message. It allows piloting, which is walking characters and building through them, and the debug free camera. Each client stores its chosen `player_game_control_mode` and character in its gameplay focus: a fixed view of the world spawn, the debug free camera, or one of its characters ([roadmap.md](roadmap.md#views-and-control)). Vessel membership and ownership come from server snapshots. The server also checks ownership and piloting permission on control commands, and, unless the debug free camera is allowed, that one of the player's characters is within its build reach (10 m) of what every building command builds, removes, attaches, detaches or connects.

The HUD shows the current view and its status at the top left and the active key bindings at the bottom left, one per line. Buttons that open windows (**Gameplay assets**, **Profiler**) are collected at the top right and look selected while their window is open. Windows float above the HUD, which stays visible.

Open **Gameplay assets** with its HUD button or **F2**. Its view button is the **Fixed view**, looking at the world spawn, or the **Debug free camera** where the world allows it, flown with RMB and WASD. Below, one row per vessel and character lists them, with **Mark**, which shows a [marker](#markers) on it, and **Walk** on your own characters. A vessel is flown by a character at its helm ([flight.md](flight.md#vessel-commands)) and built by a character ([Building and piloting a vessel](#building-and-piloting-a-vessel)). **Create character at the world spawn** puts a new character on the ground beside the NPC monoliths and walks it; with the debug free camera it is **Create character here**, at the camera. A dimmed button means the world's limit is reached. **Show simulation groups** puts the same rows into folders: each `group_sim_tick` with its lag, and in it each `group_sim_physics` with its member count and origin speed. Clicking a folder closes or opens it. `(in N)` after a name means vessel N carries it. The explorer supports mouse selection, Tab/Shift+Tab and Enter. Esc closes windows in the order given in [key_bindings.md](key_bindings.md#interface), as does **×** in a title. Drag the window by its title and resize it from the bottom-right grip; the asset list shows as many rows as fit and scrolls with the wheel or its scrollbar. Gameplay controls keep working while the explorer is open. If the focused character disappears, the camera falls back to the debug free camera or the fixed view according to session permissions. Terrain editing uses the debug free camera.

## Multiplayer
`network/session.cpp` owns both local and TCP sessions. Terrain commands follow this route:

```text
client intent -> connection-bound player -> server command queue -> fixed gameplay tick
             -> region with its edit + command result -> client generates -> client mesh
```

The client never decides a brush, CSG edit, or extraction estimate. Each edit region carries the edit the server executed, and a replica adds it to its own list and generates edited chunks itself, exactly as the server does. A region without an edit covers baked terrain (see [Terrain](#gameplay-world-and-terrain)): a replica rejects local generation for any chunk intersecting one and requests complete chunk snapshots (content, vertex SDF, density, server version, source revision) at each required LOD, which include every later edit too.

Initial join receives the seed, server player ID, and ordered historical regions before ready. Only then can local base loading start. Later notices invalidate intersecting data; old drawable terrain remains until replacements arrive. Stale snapshots cannot clear a newer invalidation. Server runtime jobs whose edit watermark changed are retried. Reconnect receives the same metadata and requests current data again. A returning player proves the same key and profile and gets its player back. Receipts and extraction/command results travel separately from geometry. Client commands are sent serially through their receipt, preserving sequence semantics even when a command is rejected.

The wire format uses explicit little-endian integers and IEEE double bits; no C++/GLM object layouts. Transport handles partial sends/receives, bounded framing/backlogs, and handshake timeouts. There are at most 16 connections, eight outstanding chunk requests per peer, two running snapshot runtime jobs per peer, and 65,536 terrain edits per server session, plus a 4,096-command ingress queue. In the combined application pool, snapshot runtime jobs use priority 14 and local base generation uses 13. The headless pool has one priority level and no camera-driven base loader. This first transport is IPv4 TCP, unencrypted; encryption, entity replication and compression/deltas are future work. Instead of `hello`, a server list sends `host_status_request`; the server answers with `host_status` (its build ID, world name and connected players) and the client closes. Like `hello` and `rejected`, both keep their message index and layout across builds, so a list shows a host of another build as such. After the build check a TCP client proves its client key (see [Identity and factions](#identity-and-factions)); the server then binds the connection to that profile's player.

The authority writes a world checkpoint to `<slot>/world.bin`. It contains the terrain seed, edits and next edit ID, the checksum of the baked terrain file, one completed simulation tick, physics origin and origin velocity, ID allocator positions, persistent vessels with their welded layouts, poses, and linear and angular velocities, character walkers with their pose, velocity and look, the units taken from deposits and snapped off trees, and the players, player factions and faction invitations. Baked terrain is in `<slot>/terrain-<checksum>.bin`, written only when it changed; a save removes such files that neither `world.bin` nor `world.bin.bak` names. world.bin is limited to 4 MB, the volumes file to 1 GB. The writer rotates the preceding checkpoint to `world.bin.bak`. A missing primary can be recovered from that backup. By default, an incompatible or damaged primary is reported and left intact; the backup is not tried in its place.

**A save can only be loaded by the exact game version that wrote it.** The project build ID, shared by Windows and Linux, identifies that version. The loader rejects a file whose magic or build ID differs before restoring gameplay. Saves use explicit little-endian numbers, IEEE floating point, stable object, weld and terrain edit IDs, and a checksum. Runtime pointers and physics handles are reconstructed. There is no cross-version migration. Client-only code (`src/target-client/`) is not part of the build ID, so changes to the UI, rendering or input keep saves; other code changes, even unrelated ones, still refuse them, which is accepted for now.

A returning single-player user controls the local seat in the slot, the player profile `Host`, including after copying the slot to another platform. On a network host a player's key and profile get the same player back after disconnect or host restart. To play as the same player on another computer, copy `client_identity.key` from the config directory. The current TCP transport is intended for trusted playtest networks. Two simultaneous clients need distinct profiles. The host autosaves terrain changes, faction changes and vessel activity at most once per second and saves on normal shutdown. Stored throttle is reset on load.

For a disposable development save, add `--dev-wipe-incompatible-version-save` to `headless-server <port> <save_path>`. If the selected checkpoint has a valid checksum and a different build ID, the server deletes the slot's checkpoint and backup and starts a fresh world. Other files in the directory are preserved.

### Identity and factions

The rules are in [roadmap.md](roadmap.md#factions).

- **Client key.** On first use the client writes a random 32-byte Ed25519 seed to `<config>/client_identity.key`, readable only by its user (`network/client_auth`, Monocypher). The same key serves every server.
- **Handshake.** `hello` carries the build ID, the public key and the profile name. A TCP server answers with a random 32-byte `identity_challenge`; the client signs a domain tag, the challenge, its key and its profile name, and returns the `identity_proof`. Only then does the server offer its game data. A failed proof, an invalid profile name or a profile already connected is refused with a reason. The in-process client is the local seat, with the all-zero key that no TCP client may claim, and is not challenged.
- **Players.** `game_state::register_player` finds a known identity's player, or allocates one and founds its faction. Every player that ever joined stays registered, so its identity finds the same player again.
- **Factions.** `gameplay/faction.hpp` holds the shared types and the seeded NPC factions and monoliths; `faction_simulation.cpp` applies the membership and stance commands. NPC factions take IDs from 1, player factions from 64. The authority publishes a `faction_roster` with a revision whenever membership, stances, invitations or connections change; peers receive it before snapshots, as deposits.
- **Ownership checks.** Vessel commands need the vessel's faction to be the player's; character and inventory commands need the character to be the player's. Taking a seat on another faction's vessel needs that faction's stance toward the character's faction to be allied.
- **Monoliths** are static boxes installed in a simulation group's world near its actors, like terrain colliders, and rest the group's frame the same way. Clients draw them and pick them for tooltips.
- **Factions window** (Ctrl+F2, or its HUD button): the player's faction and members, invitations to accept, other players to invite, and the stance toward every other faction. Hover tooltips of parts, characters and monoliths show the owner and both stances.

### Chat

- **Messages.** A client sends `chat_say` with a line; the server sends it to every player as `chat_line`, with the sender's player and profile name. A `chat_line` from sender 0 comes from the server itself: "<profile> joined." and "<profile> left." now, and lines from scripts (`server_session::broadcast`). Text is valid UTF-8 of 1 to 512 bytes without control characters. The server allows a player one line per half second and tells it to wait otherwise, and logs every line. A line starting with `/` is a command for [scripts](game_data.md#scripts-built) and is not shown to the others; each script's replies go to the caller alone and its broadcasts to everyone.
- **Not kept.** Lines are not saved, and a player who joins later does not see earlier ones.
- **Chat window** (`ui/chat_window`, Y or its HUD button): the last 200 lines, server lines dimmed, and the line being written, focused on opening. Enter sends it and closes the window; Esc closes it. While the window is closed, the last few lines of the past 10 seconds show above the key hints at the bottom left, without taking the pointer.

### Manual first multiplayer check

In VS Code, select **multiplayer: 1 server + 2 clients** in Run and Debug and press F5. The compound builds both targets and launches the host on port 7777 alongside two joining clients. Clients retry until the listener starts; no Python launch helper is required. It uses the existing CodeLLDB debugger. Each process has its own `logs/vscode-*` directory; terrain saves to `saved_game/vscode-multiplayer`. All three use `build/game/artifacts/RelWithDebInfo` as cwd and receive path environment variables for resources, logs, and saves; each client has its own config directory, so its own client key. Stopping one compound debug session stops all three.

Run these in separate terminals with `build/game/artifacts/RelWithDebInfo` as cwd:

```sh
export RETRODRIVE_PATH_DATA=../../../../data RETRODRIVE_PATH_ASSETS=../../../../assets RETRODRIVE_PATH_SHADERS=../../../../src/target-client/graphics/shaders
RETRODRIVE_PATH_LOGS=./logs/server ./server.exe headless-server 7777 ./saved_game/network-test
RETRODRIVE_PATH_LOGS=./logs/client ./client.exe multiplayer-join 127.0.0.1:7777
```

1. Use the same build ID. Fly to terrain (right mouse look, WASD/Space/Ctrl, wheel for speed).
2. Left click extracts, middle click adds solid, eight metres ahead with a three metre radius. Check the applied tick/extraction log and eventual mesh update; F3 should show an advancing terrain revision.
3. Close and reconnect the client to the still-running server. Revisit the same coordinates: the edit should remain. Optionally stop/restart the host with the same save path and check it again.
4. Optional two-client manual check: launch a second client with another `--player-profile` and separate log directories, move both to the same coordinates, edit from either client, and verify both converge. Close one during loading and verify the other continues. This two-client integration check is deliberately not automated yet.

CTest's `authoritative_terrain_network` covers one peer at a time: codec/truncation, fragmented TCP, replica guards/stale revisions, local play, remote edits/extraction, cache invalidation, reconnect, build rejection, and terrain checkpoint restore. GUI mesh appearance and mixed Windows/Linux runtime behavior still require the manual check. `single_client_host_process` additionally launches the actual combined and dedicated hosts in turn, checks full surface snapshots and vessel spawn/control/despawn, waits for autosave, and verifies identical terrain data after restart.

## Simulation commands and session ownership

`game_state` owns authoritative terrain and optional physics. Its terrain accessor is read-only to clients. Each displayed kind (vessel parts, character walkers, the build preview) has its own visual record holding its render objects in `gameplay_world_rendering`, which the render thread owns (`gameplay/vessel_presentation.cpp`). Every rendered frame poses them from the displayed states that the main thread copies into the frame packet. `game_state::sample_vessels` and its siblings interpolate those between snapshots at the render clock (`vessel_render_time`, advanced by frame time about 0.1 s behind the latest snapshot); there is no generic client object tree. Render handles are local presentation references, not server/network entity IDs.

The server designates player, vessel, accepted-command, and terrain-edit IDs. A client request contains its connection-local sequence and a typed payload, with no proposed world/command identity. The caller supplies the connection-bound server-assigned player identity separately. Local play uses the same message codec and server ingress through an in-process channel in the combined executable. Ingress validates membership, sequence, payload, and queue capacity without mutating the world. The next fixed simulation tick applies the accepted batch in server receipt order, before physics, and returns server IDs and the actual applied tick. Clients collect only their own results. Disconnect clears queued requests and results. Sequences restart on reconnect. A player profile keeps its player ID across reconnects and world loads.

`task_group` owns callback lifetimes on the shared application worker pool. Each terrain loader and client mesh manager has a group; dependent groups attach to their owning `game_state`'s parent group. Closing that state closes/joins its dependent groups before its world storage is destroyed. A local client session contains separate replica and authority states; closing the replica alone does not join the authority's groups. Closing releases unstarted callback captures immediately, signals running runtime jobs, and waits for those callbacks/captures to finish. Pool shutdown drops queued tickets and rejects new submissions. Exceptions from scoped runtime jobs are reported back to the owner instead of escaping a worker. Ending a session leaves the application pool running.

The mesh manager's explicit close also cancels pending uploads, hides/removes render objects, and retires active/staged GPU meshes on the render thread. `render_thread::release_world` runs it before the game state is closed; RAII task-group cancellation remains the fallback on all destruction paths.

### Physics and origins

The authority keeps actors in simulation groups (see [simulation.md](simulation.md#grouping)): actors that could touch share one `group_sim_tick` with one `group_sim_physics`, and groups merge and split as actors approach and separate, so actors may be anywhere in the world. Each group's Jolt world is created with the group; replicas reject this. Sessions that never spawn an actor have no groups and leave physics uninitialized. Groups step in parallel as runtime jobs on the session's thread pool; each Jolt world uses its own single-threaded job system. The wrapper uses zero gravity and zero body damping, local float Jolt coordinates, and a separate absolute double-precision world origin. The origin moves with the group's mean velocity and is rebased onto its centre, so fast fleets keep small Jolt coordinates. Compartments carry the actors inside them and give them local gravity ([simulation.md](simulation.md#carry)). Client render origins do not move that simulation origin. Terrain colliders and terrain gravity are described under Gravity and orientation; temperature simulation remains unimplemented.

### Building and piloting a vessel

Walking a character, press **B** to build and again to stop; seated it can't. The build keys take the place of the hands and tools keys while WASD still walks. The pointer aims, or the crosshair while looking with RMB, within the character's build reach of 10 m from its centre; farther, the preview is red and the hint says it is out of reach. Aiming at one of your faction's vessels previews the chosen part on it. Aiming at no vessel previews the part as a new vessel's first part, upright against local gravity: it rests on the aimed terrain within reach and otherwise floats a little ahead. Click to place it; the server starts a vessel from it, and building carries on. With the camera detached near your faction's buildings, B builds from the free camera too, still within the character's reach; the debug free camera builds anywhere. A foundation, such as the concrete slab, must touch the ground, and makes the vessel a building that never moves ([construction.md](construction.md#starting-vessels-and-buildings)). Vessels belong to the creator's faction, whose members may all pilot and build them, up to 4096 per session. Unless the world's Free construction rule is on, your character nearest the part within 10 m pays for it from its inventories and storage in its reach: a stored assembled part if there is one, otherwise the inputs of a recipe that makes the part. The hint under the placement hint says what it will take ([construction.md](construction.md#building-from-materials)). Removing a part destroys it; dismantling and detaching into storage are planned. Build and piloting keys are listed in [key_bindings.md](key_bindings.md#build).

The **Build** window opens with build mode and **O** shows or hides it. On the left it lists the part catalog by category (see [game_data.md](game_data.md)); click a row or press its slot key to select it. On the right are the chosen part's mass and description and everything it is placed with, each also on a key: pitch, yaw and roll in degrees, dragged or typed, with ±90° buttons and Reset; centering on the aimed face; fitting a corridor between two free hull ends, where the first click picks the end it starts from; the hinge's rigid or turning choice; and its shape's parameters. Below them it names the keys that act on built parts: Del removes the aimed part and T attaches or detaches it.

Parts with mounts snap: aiming near a free hull end or port places the selected part on it, preferring the mount nearest the view ray and the orientation closest to the build rotation. Port parts can only be placed on a port ("Aim at a hull port."); a hull section snaps end to end or can be placed on any face like other parts. A quarter turn of a port part changes its direction: a propeller pushes along or across the hull, a control surface stands along the flow, where it steers (a rudder on the ceiling, an elevator on a side), or across it as a brake ([flight.md](flight.md#control-surfaces)).

Pipes, cables and shafts join sockets on parts, inside one vessel; nothing flows or turns through them yet. See [pipes_and_cables.md](pipes_and_cables.md) for the rules and [key_bindings.md](key_bindings.md#build) for laying them from the Build window.

Loose parts such as the cargo crate are attached and detached with **T** (see Loose parts and attaching). Chairs and tables, and carrying and packing furniture, are planned in [furniture.md](furniture.md). The order of all planned work is in [roadmap.md](roadmap.md).

A vessel is flown from its **Helm**, a part that stands on a floor: a character on it (Take the helm on the interaction panel) commands the vessel with the seat keys, D/A yaw, W/S throttle, Space/LCtrl buoyancy and T/G pitch, and the key hints and status line show the commands and the vessel's motion ([flight.md](flight.md#vessel-commands)). Throttle and buoyancy stay where they were set; yaw and pitch return to zero on release. For straight flight in open space, weld the unrotated rocket engine to the frame's rear face with **LAlt** held and a helm onto the frame, then raise the throttle from the helm. Each thrusting part applies force along its thrust axis at its application point, and Jolt computes the response around the compound body's mass-weighted center. Linear and angular momentum continue in open space. Engines idle while no player of the owning faction is connected; the throttle keeps its setting.

A propeller engine pushes only while a character is on its seat (see Character walkers) and there is air: its thrust is scaled by air density over 1.225 kg/m³, so it does nothing in open space. Terrain gravity pulls vessels, but buoyancy does not act yet, so an airship falls. Planned flight (seat inputs, vessel commands, wires and automation) is in [flight.md](flight.md).

### Follow camera

Views belong to characters: walking looks through the character's eyes, and **V** detaches the camera only by the character's awareness skills, which every character has until skills exist ([roadmap.md](roadmap.md#views-and-control)). Your own character becomes visible while the camera is detached, and **V** again returns to its eyes. Choosing another view reattaches.

- **Vessel awareness.** On a helm, V orbits the helm's vessel: RMB drag orbits and the wheel sets the distance, while the seat keys still fly it. The orbit's offset is held in its own frame, whose up turns toward gravity's up where gravity holds and stays put in free space, so the camera travels with the vessel but doesn't spin with it. It starts behind and above the vessel.
- **Battlefield awareness and colony management.** Outside every vessel, V lets the camera fly freely (RMB look, WASD, Space/Ctrl, Shift, wheel for speed) while the character stands still. Once the character is farther than 50 m, the camera keeps its offset from it each frame. Within 100 m of one of your faction's buildings, the vessels with a foundation, B builds from the free camera, still within the character's reach.
- Aboard a vessel, or seated on anything but a helm, the camera stays in the character's eyes.

Part records in the game data give convex pieces or a corridor shape kind, density, and modules such as engine thrust. A corridor's length or angle is chosen in the Build window, or fitted between two free hull ends with **G** ([construction.md](construction.md#parametric-parts)). Picking, rendering and physics use the same geometry. A vessel's `structure_layout` lists its parts at their poses as built, with a weld for each pair of parts that touch. Welds reference stable part IDs and allow arbitrary position and rotation. A hinged corridor not built rigid splits a vessel into bodies joined by a motorised hinge ([construction.md](construction.md#joints)). A vessel's origin is the centre of mass of its heaviest body, kept there as parts are added and removed ([construction.md](construction.md#starting-vessels-and-buildings)). Removing a part is refused while it would cut the vessel in two, and removing the last part removes the vessel. The server checks ownership, layout revision, surface contact, and penetration on the fixed tick. A world allows as many vessels and characters as its engine settings, 4096 vessels and 64 characters by default, and vessels have as many parts as its parts-per-vessel setting, 64 by default. A limit only refuses creating more: a world loaded with a lower limit keeps what it has. Saves and the wire have no count limit of their own. A spawn joins the simulation groups it would merge with, or starts a new one ([simulation.md](simulation.md#grouping)). Vessels collide with other vessels and with terrain. Vessels persist across owner disconnects and world saves.

The server sends the complete layout at join and on revision changes, before its matching motion snapshot. Motion normally publishes at 20 Hz with a 100 ms presentation delay. Throttle expires after 15 `tick_game` (0.25 s) without refresh.

### Character walkers

Open **Gameplay assets (F2)** and select **Create character at the world spawn**. Each player may have up to the world's player character limit (3 by default), and up to 64 per session; only that player walks them. The same window enters a character and returns to another view. Keys are listed in [key_bindings.md](key_bindings.md#character). Look is relative to the carrying body, and detaching the camera stops the character.

Inside a compartment, the enclosed space of a hull section or corridor, the character is carried: it follows the thrust and spin of the compartment's body and falls toward the compartment's floor at 9.81 m/s². A seated character outside every compartment is held to the seat's part. Elsewhere, on an open frame or flying past a vessel, nothing carries it: terrain gravity pulls it, and it stands on terrain where gravity holds it upright; elsewhere it floats. The EVA backpack pushes with 400 N along the look, so carried items slow it. The HUD shows the carrier. Characters are yellow humanoids of rigid pieces (body and two arms); the visor marks the front. Your own character is hidden in first person and shown while the camera is detached.

Parts with a lever (burner, propeller engine, control surface, hinged corridor) have a seat, of the seat kind Lever or, on the hinged corridor, Hinge lever ([flight.md](flight.md#seats)); a part may have several. Aim at the part within reach of a seat's handle (1.6 m from the character's centre) and press **T** to get on the nearest free one; **T** again gets off. A seat holds one character, who is then in the Seated action state, and the seat counts as manned from the next tick. Seated, the walking keys feed the seat's inputs instead, labelled in the key hints with the seat kind's names: on a hinged corridor's Hinge lever, A and D are Turn ([flight.md](flight.md#seats)). Seated, the character does not walk; its body turns to the handle and both arms reach for it. Walking away is not possible, but being pushed more than 2.1 m from the handle, or the part being removed, gets it off. The character stays on the seat when focus moves elsewhere, and the seat is saved with the world.

### Gravity and orientation

Uncarried vessels and characters fall in the terrain's gravity (see Environment); sleeping bodies stay asleep. A vessel passes its share to what it carries, so passengers fall with it, except while it rests on terrain: the ground holds it then, and passengers feel only its local gravity. Inside a compartment the felt gravity is therefore always 9.81 m/s² toward the compartment's floor, wherever the vessel is.

Gravity holds views and characters upright by an alignment of smoothstep(0.5, 2, |g|) with g in m/s² (`src/gameplay/orientation.hpp`): 1 below about 3.2 km over a flat link surface and inside any compartment, 0 above about 3.7 km. Views keep a full orientation, so nothing is locked to world Y.

- Yaw turns about a blend of the view's up and gravity's up, so the horizon stays level where gravity holds and the view turns about its own head in free space.
- Pitch stops 86° from the horizon at full alignment. Roll (Q/E) fades out as the alignment grows.
- Each frame the view rolls about its own forward axis toward gravity's up, with a time constant of 0.25 s at full alignment, and eases back inside the pitch limit. Where it looks never jumps; a view arriving upside down rolls upright.
- A character's body stands on gravity's up and faces its look across the ground; in free space it takes the whole look. Characters walk only where gravity holds them. Floating, W/S/A/D, Space and Ctrl thrust along the look.
- Boarding or leaving a vessel re-expresses the look in the new frame without moving it; levelling then eases it to the new up.
- A free camera uses the gravity at the camera, and the vessel orbit the gravity at the vessel.

Under the focus, the HUD shows speed against the carrier or the world, vertical speed where gravity holds, the gravity felt (Gravity, Weak gravity or Zero gravity) the air density outside and the wind speed there.

### Loose parts and attaching

A cargo crate is a part: a 0.8 m, 60 kg box with a 450 L hold, in the Storage category of the Build window. Started as a new vessel it is a loose one-part vessel, carried, pushed, grouped and saved like any vessel. A vessel started inside a compartment moves with the compartment at that point. While building, **T** on a loose one-part vessel of your faction resting against another of its vessels attaches it there: the client squares it up against the face nearest it, and the usual weld rules apply. **T** on a part of a larger vessel detaches it into a one-part vessel where it stands, moving as the vessel did at that point; this is refused while it would cut the vessel in two. Both keep what the part holds. See [furniture.md](furniture.md).

### Inventory

See docs/inventory.md. The inventory window (I, or T on a part with storage such as a crate) lists your character and the parts with storage within 3 m on the left, nested containers below the inventory holding them. The right side shows the selected inventory: its capacity, then each stack with quantity, volume and mass. Drag a stack onto any inventory in either pane, or onto a container row on the right; hold Shift while dropping to move half the stack. Click a container row to open it. Refusals show in the footer, next to the character's mass. Only your character moves items; carried mass counts in physics.

### Planned simulation architecture

Lagging simulation groups, fluid and heat circuits, gravity on the glide path and time warp are planned in [simulation.md](simulation.md). Today every group advances every authority tick; none lags.

## Gameplay world and terrain
The world is generated by a seed.  
The topology is a web of capsule-shaped links (15 km radius) and spherical junctions (25 km radius), with one deterministic jittered junction per 150 km grid cell. Candidate links are limited to 220 km and selected by a seeded 0.5 spawn probability. Gravity and air come from the generated rock blurred over 4 km; see [Environment](#environment).

Current attempt is v4 direct cascade compute.

The world has 16 LODs and a fixed chunk size of **32^3 cells**. The authoritative representation is a procedural signed field plus server-owned sparse edits; chunks cache sampled SDF and density data. There is no alternative chunk-size configuration. The current dimensions are:

**upward, coarse, large**   
LOD15 **Root chunk** 8192m cell, 262144m chunk  
...  
LOD0  **Leaf chunk, canonical** 0.25m cell, 8m chunk  
**downward, detailed, precise, small**   

On the authority, canonical terrain is a continuous, deterministic signed-distance field, baked volumes, and an ordered sparse set of terraform CSG commands. A replica receives the commands and generates the same chunks; where terrain is baked it uses received authoritative chunk snapshots.

Once 4,096 edits exist, the authority bakes them: for every chunk at every LOD they influence, it keeps the encoded lattice after those edits where it differs from the generated field, with the last baked edit ID as its watermark, and then drops the edits. With workers, two chunks bake at a time as runtime jobs. Generating a baked chunk starts from its baked lattice and applies only later edits. The int16 encoding and the CSG minimum and maximum are monotone, so this equals applying every edit to the generated field, bit for bit; the headless check compares both. A baked chunk is never classified empty or solid from its centre. Gameplay samples in a baked chunk interpolate its lattice, as a replica does with snapshots. Rock colour is a separate deterministic function of the seed, the position and the biome records (`terrain_color`, [natural_resources.md](natural_resources.md#biomes)) and is never stored. Generated chunks are disposable caches of that field, not canonical world state. A request for one LOD creates exactly that chunk and never materializes descendants.

LOD15 contains the topology field. LOD12 adds a bounded continuous noise band, LOD9 adds a smaller band on top of LOD12, then LOD6, LOD3, and LOD0 repeat the pattern. Each band is introduced linearly over the three LOD steps leading to its checkpoint: for example, LOD14 and LOD13 sample the LOD12 band at one-third and two-thirds strength before LOD12 reaches full strength. Chunks evaluate these continuous bands directly at their own world-space lattice positions; intermediate chunks never depend on materialized checkpoint chunks. Each checkpoint uses two continuous noise octaves, visibly shaping the surface while retaining its large-scale silhouette.

Each surface chunk stores an (N+1)^3 signed-distance vertex lattice for its N^3 mesh cells, where N is the fixed chunk size, 32. Gameplay density is separate: an N^3 cell-centred volume-fraction approximation derived from the eight surrounding signed samples. Chunks classified as uniformly open or solid store only that classification.

Two CPU mesh algorithms are available. The default is **smooth**; the **cubic** mesher lets surface-classified chunks emit axis-aligned faces from cell density without consulting neighbors, including walls at chunk edges. Uniform empty/solid chunks produce no mesh. **F5** switches between cubic and smooth algorithms and streams replacement meshes. In smooth mode, marching tetrahedra transforms signed-distance samples into a rendered mesh. Same-LOD borders share identical global lattice positions. At a mixed-LOD face, the fine mesh samples the coarse face's piecewise-linear field, so both sides agree on the boundary zero crossing. Edge and corner contacts choose the coarsest incident field canonically, removing the ambiguity where several LODs meet. Inside the fine chunk, its own field is shifted by the coarse-minus-fine difference measured at the face, and the shift fades out over half a chunk (16 cells). Same-LOD neighbors read that difference from the lattice line they share, so they agree where they meet. A sample of exactly zero is treated as just outside, so cut vertices never coincide on a lattice point and the surface stays closed. Vertex normals average the gradients of the tetrahedra that cut them, which stays correct for sliver triangles. Transition geometry stays inside its owning chunk; there are no overlapping face skirts.

Each simulation group installs static LOD0 terrain colliders around its actors: every chunk within an actor's bounding sphere grown by 1 m and by what its speed covers in two ticks (up to 16 m), kept for a second after it was last needed. `world::surface_may_be_near` skips actors farther from any surface than the field's Lipschitz bound allows, counting edits and baked boxes. Collider chunks are built without entering the world's chunk cache and cut by the renderer's own marching tetrahedra (`src/gameplay/terrain_surface.hpp`); a shared cache keeps 1024 shapes by chunk and source revision. A collider is replaced only when its lattice content changes, so a bake finishing at any tick changes nothing. A group's frame rests while it has colliders (see [simulation.md](simulation.md#physics-world-and-origin)). Interiors have none. `sample_open_space` currently compares a signed-distance sample at the query center against the radius; it does not query cached coarse chunks or perform a full volume/collision test. Coarse-first gameplay space queries remain a design goal, not a wired simulation feature.

Trees within the same reach get static trunk cylinders ([natural_resources.md](natural_resources.md#trees)).

Interest is what brings unloaded terrain and other static objects alive, and it comes in two kinds. **Soft interest** is the `world_partition` interests: cameras and predictive loading. It feeds runtime jobs and caches and may change only how soon something is ready. **Hard interest** is what the simulation touches, today the collider reach of simulation groups; planned, only of groups where something ticks ([simulation.md](simulation.md#pausing-plan)). A tick builds what its hard interest needs within that tick when no cache holds it, so no result depends on when a runtime job finishes. Caches keyed by content serve both. Everything the simulation computes comes from hard interest.

Sparse sphere CSG edits change canonical terrain on the authority. A CSG edit also changes field values outside its sphere, so chunk lattices apply an edit only within two cells of its sphere, and every edit lookup (chunk generation, cache freshness, LOD15 roots, replica edit bounds) widens the sphere by those same two cells of the chunk's LOD. Same-LOD neighbors therefore store identical samples on their shared faces; otherwise a hole dug near a chunk face cracked open. Cached old data remains available until replaced. `world::extract_sphere` runs on the server and returns an approximate pre-edit solid volume in cubic metres. It does not calculate extracted mass or update an inventory; a future material system could convert volume to mass using bulk density. With the debug free camera, left click requests extraction in a 3m-radius sphere eight metres ahead; middle click requests adding solid in the same sphere. F4 toggles terrain debug coloring through two complete rainbow cycles from LOD0 to LOD15; retained active-cover chunks are colored too, making any accidental overlap directly visible.

### Environment
`terrain_system::environment_at(seed, position)` (`src/gameplay/terrain.cpp`) gives gravity, pressure, temperature and air density from the generated terrain and the seed's climate alone. Terraform edits are ignored.

- **Blur.** Occupancy is a soft 0-1 step of the LOD12 signed distance (800 m wide). It is averaged over a sphere of radius w = 4096 m, four LOD12 cells and close to a quarter of the link radius. The blurred value b is stored on the cell corners of LOD12 chunks, with one extra corner before and two after on each axis, so a uniform cubic B-spline (smooth, with an exact gradient) reads one chunk only.
- **Generation.** The first reading in an LOD12 chunk generates it through a `deterministic_generation_cache` keyed by seed and chunk, like root topology. Occupancy is sampled every 512 m over the chunk plus the kernel reach, skipping 2 km blocks too far from the web to hold a surface, and each corner averages the samples inside its sphere. Chunks that are all open or all rock store only that. A chunk crossing a surface takes about 0.3 s; one far from any surface takes far less. The cache is never evicted.
- **Altitude.** Above a flat surface, b falls from 0.5 at the surface to 0 at height w. Inverting that curve, h = w * 2cos(acos(2b - 1)/3 - 2π/3), turns b back into metres.
- **Gravity** points down the gradient of b and is 9.81 m/s² from the surface to w/4, then fades smoothly to zero at w. It depends only on b, so it is conservative. Uncarried actors fall in it (see Gravity and orientation).
- **Air.** Pressure is 101.3 kPa * exp(-h / (w/2)), faded to zero over the top 40 % of the kernel. Temperature is the temperature of the biome climate ([natural_resources.md](natural_resources.md#biome-climate)): it falls about 11.7 K per km of the ground's elevation plus height above the ground, so a peak and a vessel's altitude cool alike, down to 200 K. Density follows the ideal gas law.

The atmosphere therefore ends exactly at w above a flat surface, because a sphere kernel has a hard edge. Curved surfaces read lower b (a link's surface reads about 200 m of altitude), and the LOD12 mountains (up to 6 km) are blurred away, so summits get the same pressure as valleys; only temperature follows them. The headless profile on the default seed reads 9.5 m/s² and 90 kPa at the surface, 57 kPa at 1 km, 36 kPa at 2 km and 18 kPa at 3 km.

### Generation readout
F3 lists what generated the terrain at the camera: the LOD15 root with its junction and link counts; the nearest junction's cell, jitter and surface distance; the nearest links' cells, spawn roll against chance and surface distance; for each noise band (LOD12, 9, 6, 3, 0) its cell, primary and detail noise, contribution and the eight lattice values around the camera; and the signed distance seen by every LOD from 15 to 0 with the chunk index there. Coarse bands belong to parent chunks, so a leaf position shows all of them.

### Generation meta
Generation metadata is immutable topology acceleration: deterministic junctions and links plus a BVH cached per LOD15 root. It can always be discarded and regenerated from the seed. Terraform commands are indexed by intersecting root but remain separate authority-owned persistent state. Replica edit bounds are indexed separately and gate local generation; they are not executable CSG. Chunk workers take immutable snapshots, compute outside world locks, and publish only if their edit revision remains current.

Deterministically generated terrain data use a common `generate_*` factory shape with immutable results. Keyed results use `deterministic_generation_cache`, which runs different keys concurrently but lets identical requests share one in-progress result. The reused data is:

- root topology and its BVH, keyed by world seed and LOD15 root;
- transient chunk builds, keyed by chunk id and captured edit revision, before publication to the world's durable chunk cache;
- chunk-local value-noise lattice blocks, generated once per active octave and reused across all 33x33x33 SDF samples without entering a global cache.

Terrain attention schedules cold LOD15 root topology as independent prerequisite runtime jobs and admits a chunk only after observing that its root data is ready without blocking. Root and chunk work use separate bounded admission windows sized from the worker count (with a minimum of 64 runtime jobs), and their queued and running phases are tracked separately so obsolete queued work can be discarded while active work continues to count against admission. There is no fixed per-update submission throttle.

Each `game_state` instance owns a terrain world, loading requests, scheduling, and a chunk cache (`gameplay/terrain.hpp`). Authority and client replica are separate instances, including in New Game. The running client registers its camera interest in its own replica's `world_partition`. That local partition generates only unedited chunks and selects covers; the session requests missing edited chunks from the authority. The host's network snapshot runtime jobs calculate those requested chunks in its own world, sharing its cache across peers. Camera POIs and full interest covers are not replicated.

The `world_partition` API can maintain several independent interest handles, each with POIs, desired leaves, and a data-ready fallback cover. It unions requests within that one world/partition; the union is not a visual cover. Removing one interest preserves demand from the other interests in that partition. This is not one shared camera-interest union across remote clients. Registration, updates, release, and loader servicing run on the owning thread.

There is no automatic chunk/topology eviction policy. Published chunks stay in their owning world; root topology stays in a process-wide keyed cache. Transient in-progress chunk entries are removed after publication, and immutable snapshots can outlive their lookup entries.

The client publishes its camera position through its interest handle before loading is serviced. Fixed gameplay ticks do not read the camera or run the loader. Loading runs once after catch-up ticks, including on iterations with no fixed tick. Unchanged POIs retain their selections and priority order; runtime job completions, chunk publications, and edits wake loading without requiring camera movement. A settled loader returns without scanning the generated cache.

Each interest selects octree leaves in axis-aligned cubic distance bands around its points of interest, keeping face-, edge-, and corner-touching leaves within one LOD. It also requests their small ancestor closure, coarsest first. A data-ready parent stays available until every child subtree can replace it; this says nothing about GPU readiness. `client_state` owns its terrain render manager, CPU mesh runtime jobs, uploads, and visible cover. Mesh workers consume immutable versioned chunk snapshots and never generate or mutate gameplay terrain. The renderer keeps the old GPU-ready cover until every replacement mesh is ready, then switches parent/child geometry in small atomic octree transactions. It advances only one octree level per transaction, so fine terrain does not wait for an entire LOD15 root. Replacement meshes remain off-scene while staging. A transaction switches together with every transaction that replaces a face-, edge- or corner-touching chunk of the cover not yet shown as planned, so touching meshes on screen always come from plans that saw each other: same-LOD neighbours changed by one edit, neighbours splitting or merging side by side, and mixed-LOD meshes linked by a coarse-boundary dependency commit in the same frame. The price is larger transactions while streaming: a front of touching changes waits for its slowest mesh.

Known minor problem: moving near the surface can still open a hole into the void for a moment where chunks change LOD. A chunk that is uniformly air or rock keeps no samples, so it is neither meshed nor borrowed from. Beside a coarser chunk whose surface reaches their shared face, nothing closes the strip between the coarse surface's edge and the finer surface in another chunk; a finer chunk beside a uniform coarser one cannot adapt its face. The hole lasts as long as that arrangement of LODs. Fixing it would mean generating samples for uniform chunks that touch an LOD boundary and meshing and borrowing with them. Retired scene records are hidden immediately even though their destruction is deferred for frames-in-flight safety. Bounded in-flight work and retained generation results preserve useful progress across POI changes; they do not guarantee immediate fine terrain at every moving viewpoint.

A single client preparation runtime job builds cover/dependency transactions from immutable snapshots. Ancestor closures, unaffected mesh plans, and replacement groups are cached across preparations; unchanged frames do no cover reconstruction. Completed meshes wake only their affected connected transaction. Preparations from a slightly older camera revision remain useful for the same consumer, so moving every frame does not starve streaming. Old prepared maps are also released on workers. Session task groups finish callbacks before the client/game state is destroyed.

`terrain_render_manager::set_work_limits` controls a cooperative main-thread deadline (2 ms by default), completions (16), mesh submissions (16), atomic commits (64), and uniform empty stages (256) per update. Uniform chunks stage immediately without mesh runtime jobs or borrowed boundary plans. The old visible cover remains until all members and exact coarse dependencies of a connected replacement are ready. A connected commit is indivisible and may finish beyond the deadline; the next component waits until another frame. A zero time budget pauses streaming work.

Smooth extraction emits indexed triangles directly, reusing the seven tetrahedral lattice edge types in two rolling planes and sharing exact-zero lattice vertices across incident edges. It avoids triangle soup, per-vertex hash allocations, and a separate weld pass.

The world format uses exactly **32 cells per chunk axis**. At LOD0, cells are 0.25 metres and chunks span eight metres. LOD distances and interest-root coverage derive from that chunk size. There is no 16-cell build option or size-comparison pipeline. Changing chunk size is a source change, so it changes the build ID and makes existing saves and peers incompatible.

## Rendering

Static meshes only; skinning and the art asset pipeline are planned in [art_assets.md](art_assets.md).

The primary deferred pipeline uses bindless material texture arrays with a shared sampler. Renderer handles and descriptor-array indices are process-local residency state, not persistent asset IDs.

### Shader compilation
Use HLSL, compile to SPIR-V in runtime. Ship the DXC library with the application.

### rendered_window
A package of a window and a swapchain. GLFW answers size queries on the main thread only, so the main thread caches the framebuffer size for the render thread.

### Render thread

After initialization only `render_thread` uses the renderer and `render_scene`, and it does all the waiting. Each frame it waits for a free frame slot and swapchain image, then for the frame rate limit, then asks the main thread for a frame and wakes it with `glfwPostEmptyEvent`. The main thread sleeps in `glfwWaitEventsTimeout` until input, a frame request or the next server tick, and never waits for rendering. Every pass runs due server ticks, the network and terrain loading. On a frame request it also reads input, updates the UI and camera, samples the displayed states and answers with one `render_frame_packet`:

- the UI geometry, collected by `dom_render::collect_frame` and uploaded by `dom_render::submit`;
- in game, a `gameplay_world_frame`: view, displayed states, focus and build preview, terrain debug modes, and the terrain cover, copied only when the interest's revision changes. Vessel layouts and inventories are shared pointers, so copying the states is cheap;
- once per session, the new `gameplay_world_rendering`, which the render thread owns from then on;
- the applied graphics settings, which the render thread uses from that frame on.

One request gets one packet, so packets can carry changes. Closing a session is the one place the main thread waits: `release_world` returns once the render thread has closed the world rendering. A minimized window gets no frames; the render thread checks again every 16 ms.

### render_scene

A GPU-free collection of CPU render-object records, separated by pipeline and referenced through generation-checked handles. The scene stores high-precision object anchors but has no single origin: each submission supplies its own `render_origin_world`, `render_to_clip`, and camera position in that render-local frame. Submit the same scene again to render a different view or origin.

### gpu_render_view

Owns the intermediate shadow, G-buffer, and post-process images. For a window submission the renderer uses its per-slot view and UI depth image, and presents to the swapchain.

For an offscreen submission, supply `p_view`, `color_target`, and `depth_target` in `render_submit_desc`. All three must have the same extent. Use the active window color format with color-attachment and sampled usage, the default view formats, and `D32_SFLOAT` with depth-attachment usage. Both target images are single-sample, single-mip, single-layer images with storage separate from the view's intermediate images. The caller owns the images. Each submission clears the color and UI depth before drawing. The 3D depth used for lighting lives in the view's G-buffer. To compose scenes, render them into separate color images and sample the results in a later pass.

#### Submission synchronization

Submit and wait on the renderer thread. Each serial belongs to the renderer that returned it.

1. Call `begin_frame_uploads()` for each submission. It waits on the previous use of that frame slot before you write dynamic geometry or the renderer reuses its command buffer and descriptors.
2. The renderer records attachment transitions and a color write-to-read barrier between the lighting resolve and overlay pass. Offscreen submission skips swapchain acquire and present. It leaves color in `SHADER_READ_ONLY_OPTIMAL` with shader reads ordered after the color writes. The UI depth image stays in `DEPTH_ATTACHMENT_OPTIMAL`.
3. `render_submit()` returns a queue serial. Call `wait_for_submission(serial)` before reusing, resizing, or destroying the supplied view or images, and keep them alive through later GPU consumers as well. A later draw on the same graphics queue can sample the offscreen color directly after submission. Arrange any other queue's synchronization and queue-family ownership outside this API. The caller must make earlier external accesses complete before submitting their targets and keep each `gpu_image`'s recorded layout accurate.

### pipeline_primary

The active deferred path renders cascaded shadow maps, a geometry G-buffer, and a fullscreen resolve combining material sampling, lighting, and fog. CPU terrain meshing is a separate subsystem. The G-buffer stores the shading kind and material slot plus interpolated surface attributes. Mesh-local AABBs are transformed and frustum-culled per view before drawing.

Mesh upload can also go through a thread-safe producer queue (`renderer::queue_primary_mesh_upload`) instead of the blocking call: CPU mesh arrays are prepared off-thread and uploaded on a later render tick in priority order (larger priority first, FIFO among equal priorities). Vulkan work stays render-thread-only. A per-frame byte budget (8 MiB) and cooperative CPU time budget (1 ms) limit upload work per tick. `set_primary_mesh_upload_time_budget` changes the time allowance; zero pauses uploads. A first indivisible upload may exceed either budget so it cannot starve; a separate configurable backlog limit (256 MiB by default) rejects new work with an invalid ticket before queued CPU storage can grow unbounded. Tickets expose queued/uploading/ready/failed state and support cancellation; a replaced mesh's buffers stop being recorded immediately and are only actually freed once submission fences prove prior GPU use has completed.

#### mesh_simple

Positions, normals, tangents, and texture coordinates remain float. Vertex tint is packed RGBA8; the categorical 16-bit material slot is flat across a triangle, with `0xffff` selecting the rendered object's fallback material. A renderer material slot is transient runtime state (bindless atlas residency), never a persistent asset identity — any system with its own material IDs (saved or otherwise) must resolve them to a currently-resident slot before mesh upload.

#### shading_simple_pbr

### pipeline_simple
Simple forward pipeline.

## Input

See [input.md](input.md) for the design. GLFW callbacks queue timestamped key, mouse button, wheel, cursor motion and focus loss events. Once per frame `input::controls` hands them to the resolver with the active scopes, and gameplay and UI code read actions: `once` firings, `continuous` states and `axis` values. Nothing outside `input/` reads raw keys. Players override bindings in `keymap.json` under the config path. Default bindings are listed in [key_bindings.md](key_bindings.md).

## Graphics settings
`graphics::graphics_settings` (`graphics/graphics_settings.hpp`) is stored as `graphics_settings.json` beside `keymap.json`: the display mode (`graphics::display_mode`: windowed by default, or windowed fullscreen), VSync (`graphics::vertical_sync_mode`: on by default, mailbox or off), whether the frame rate is limited (off by default) and the limit (60 fps by default, 30 to 360, kept while the limit is off). The Settings page's graphics panel (`ui/graphics_settings_panel.hpp`) edits them on one page, a row per setting with its explanation below: the display mode with a button for each, VSync with a button per mode the device offers (plus the chosen one), the frame rate limit with an on/off button, and the limit with a slider over 30 to 360 fps, without override, recommending 30, 60, 120, 144, 240 and 360. A setting whose draft differs from the applied one has an accented label.

Applied settings reach the render thread in each `render_frame_packet`. VSync picks the present mode: on is FIFO, mailbox is mailbox and off is immediate (which tears). A mode the device lacks falls back to FIFO; `rendered_window` records the modes offered each time it builds the swapchain. A change marks the swapchain for rebuilding after the next present. Vulkan has no portable way to present slower than the display, so the limit paces frame requests on the render thread, which busy-waits until each request is due because timed sleeps are too coarse on Windows. A frame late by less than one period keeps the schedule, so the average holds; a later one restarts it.

The display mode is applied on the main thread, at start and when applied, by `rendered_window::set_display_mode`. Windowed fullscreen removes the border and covers the monitor the window overlaps most, at the monitor's current resolution, so no display mode changes; switching to another program leaves the game behind it. It uses only GLFW window calls, the same on every platform; on Linux, whether the desktop treats such a window as fullscreen (hiding its panels) is up to the window manager. Going back to windowed restores the earlier place and size, and maximizes the window again if it was. GLFW's own monitor-attached "windowed full screen" was not used because on Windows it keeps the window on top of others, so it must minimize when the player switches away.

## UI

A DOM-style box-layout tree, screen-space, rendered through the existing simple/forward pipeline.

### dom_tree / dom_node
Nodes are box or text. Hover/press/focus flags survive full layout recomputation while the same nodes exist. For click, hover and drag handlers, dispatch resolves one nearest eligible node or ancestor; it does not deliver an event to every ancestor like a full browser DOM propagation path. Drag keeps its resolved press-time target until release. Keys reach the UI only as actions: a node may declare an input scope and name an action, which makes it look pressed while the action's keys are held and triggers the action when clicked. Interaction drops cached handles when the tree pointer changes; callers clearing/rebuilding the same tree object must reset the interaction explicitly.

### dom_layout
Two-pass layout: width flows top-down (fixed, fill-parent, or flex-grow/flex-shrink for row children), height flows bottom-up (text wraps against its resolved width; a box sums or maxes its children depending on stack direction). Always a full recompute, never incremental — not needed at this engine's UI scale.

### Bitmap text diagnostics
Set `warn_fractional_glyphs` on a DOM text style or canvas label to diagnose that section's bitmap text alignment. The renderer checks the unclipped glyph origin and size in framebuffer pixels and logs the first fractional rectangle per text path. The property defaults to off. The Logs pane enables it and uses the atlas's native 16-pixel glyph height on integral framebuffer coordinates.

### UI conventions

- **Folding** is shown only by ▸ (closed) and ▾ (open) before the label: tree items, table rows, lists in the game data editor, the control settings sections. Plus and minus mean adding, removing or stepping a value, never folding.
- **Toggles** read on or off at a glance: selected is teal, unselected the plain button colour. Hover and focus lighten a control within its own hue (`ui_theme::highlight_of`), and a disabled toggle keeps a dimmed teal when on, so neither hides its state.

### dom_interaction
Hit-tests the pointer once per update for hover/click/drag. Like CSS `:hover`, the hit node and its ancestors are hovered. The `ui.*` actions press, scroll, move focus (Tab/Shift+Tab) and confirm on the focused node. A press moves focus to the nearest focusable ancestor of the hit node, or clears it when there is none. Each update ends by calling the focused node's `on_focused_input`. A `wz_pointer_transparent` node and its descendants are skipped by hit testing.

### Markers
`marker_overlay` (`ui/marker_overlay.hpp`) marks world objects on the screen with a symbol, a name and the distance from the camera, through terrain and below every window. `world_markers` (`gameplay/client_markers.cpp`) decides what is marked:

- **Assets the player marked** in Gameplay assets, in yellow. One out of view is held at the screen's edge with an arrow toward it. The marks belong to this client alone: the server and other players do not know them, and they end with the session. Your own character has no marker while you look through its eyes.
- **Deposits the tool in the main hand works on**, in blue, within the 300 m at which deposits are shown, and only in view, with the share of what each is dug for and its ease of extraction ([mixtures.md](mixtures.md#deposit-grades)). Bare hands mark nothing, since they gather loose stones and would always mark them.

A label that would cover a nearer one shrinks to its symbol; marked assets come before deposits. The overlay lays out its nodes after the camera has moved, so markers do not trail the view.

### Refreshing and what survives it

A window or menu page is a long-lived C++ object that owns its state and builds its nodes in `dom_tree` from it. Every frame its `prepare` compares what it shows with the current data and refreshes only when they differ, in one of three ways:

- **Update in place.** The nodes stay and their text, colours or button states are set (`dom_button_set`), as for the inspector's values or the explorer's rows. Everything about the nodes survives.
- **Refill.** `dom_clear_children` empties a content box and the rows are built again, as in the menu pages' lists. The boxes around it stay.
- **Rebuild.** `dom_interaction_state::reset`, then `dom_tree::destroy` on the window's frame, then all its nodes are created again, as the inventory does when its items change.

There is no comparison of old and new nodes. State survives a rebuild because it lives outside the nodes, and is matched by one of two stable identities:

| State | Kept in | Matched by |
| --- | --- | --- |
| Scroll position | `dom_scroll_view`, `dom_table` | The object: a member of the window, one for each scrolling area |
| Typed text | `dom_text_field` | The object |
| Window place, size and stacking | `floating_window` | The object |
| Selection, folding, open sections | The window's own members | The object |
| Keyboard focus, after a refill only | `dom_interaction_state` | The node's `key` |
| Pinned tooltips | `dom_tooltip_host` | The node's `key` |

A press or drag in progress ends with a rebuild, dragging a scroll bar included, and so does focus: a window that rebuilds while a field in it is being typed in must set focus again.

**Scroll positions.** `create` on a `dom_scroll_view` or `dom_table` makes new nodes but keeps the offset. Nothing is applied until the next layout pass, when the sizes are known: `on_layout` clamps the offset to the new content and places it before anything is drawn. Content that became shorter therefore ends up scrolled to its end, and a list that stays empty for a frame loses its place, so fill it in the same `prepare` that creates it. The offset also survives closing and reopening a window, unless its code starts at the top then, as the world and multiplayer pages and the Build window's details do.

What the author of a new window does:

1. Make each scrolling area its own member `dom_scroll_view` or `dom_table`. Keep it out of containers and locals that a rebuild recreates, and do not move it: its handlers hold its address.
2. Call `scroll_to_top` (`scroll_to_start` for a table) when the area is about to show something else, such as another selected object, and not when the same thing changed. Call it where the selection is set, as `world_menu_page::select` does, or, when the selection can change in several places, compare it with what was last built, as the inventory's `m_content_shown` does. Tabs that should each remember their place get a scroll view each, as the settings panels do.
3. Give rows that take focus or show tooltips a `key` naming what they show, not their position where avoidable.

Why this and not the alternatives:

- **Rebuild and match old nodes against new**, as React does, would also keep state held in nodes. It needs a second tree, matching rules and a key on every list row, while the state worth keeping already has an owner in the window object.
- **A refresh method on every element** avoids rebuilding, but each element must then handle every change to its data, including rows appearing and moving, and a forgotten case shows stale data. Updating in place remains available where it is easy.
- **Offsets stored by a name** in the tree or interaction state would work without member objects, but adds names to keep unique and entries to clean up.

The cost of the chosen way is that forgetting `scroll_to_top` leaves different content scrolled. `tests/dom_scroll_test.cpp` covers rebuilding, refilling, shorter content and several areas in one window.

### Tooltips
`dom_tooltip_host` (`ui/dom_tooltip_host.hpp`) shows tooltips for the active tree. A node's `tooltip` builds the content inside a box the host places by the pointer, kept inside the game's window. Any DOM content works. The world view offers a `dom_tooltip_source` for the vessel part, cargo crate or character under the pointer (`hovered_world_object_at`). Object tooltips are the light inspector: `ui/gameplay_tooltips.cpp` shows the rows the player pinned in the inspector ([roadmap.md](roadmap.md#object-inspector)), and a node's `on_inspect` takes `ui.inspect` to open the inspector on what the node shows.

The behaviour below is temporary: it is still being tried out in play and may change.

- Resting the pointer on the element for 0.45 s shows its tooltip, which the pointer passes through. A press hides it until the pointer rests again.
- `ui.pin_tooltip` (RMB) pins a UI element's tooltip. A pinned tooltip takes the pointer, and its own elements may have tooltips to pin in turn, up to five layers. A press inside a layer closes the layers above it; a press or RMB outside them all closes every layer.
- While a tooltip is pinned, an invisible backdrop behind the UI takes the pointer from the world view: the first click there only closes the tooltips, and the camera does not turn until they are closed.
- World tooltips cannot be pinned for now: RMB is the camera look there.
- A layer closes when its element is gone, unless a rebuilt element with the same `key` replaced it; give rebuilt rows a key, as the inventory does. Content builders may capture only what outlives the tooltip, such as a shared pointer to the snapshot they show.

### UI components
Screens and windows are built from shared parts; new UI should use them rather than styling boxes by hand:

- `ui_theme` (`ui/ui_theme.hpp`): the colours (surfaces, button states, text, info/accent/error) and metrics (glyph height, padding, gap, button padding and height, scroll bar width). DOM and canvas text default to the theme's glyph height and text colour; use multiples of 16 pixels for other text sizes so glyphs stay crisp.
- `dom_panel` and `dom_row` (`ui/dom_widgets.hpp`): a padded column for window content and panels, and a row, both with the standard gap.
- `dom_size_mode::fit`: a width that fits the content's unwrapped width, such as a button sized to its label. `max_width` caps it, wrapping the text inside, as tooltips do.
- `dom_button` and `dom_button_set` (`ui/dom_widgets.hpp`): a button with normal, hover/focus, pressed, selected, disabled and hidden looks, an optional click handler and an optional action. Setting its state in place keeps its hover and focus.
- `dom_fold_arrow` (`ui/dom_widgets.hpp`): the clickable ▸/▾ mark for anything that folds.
- `dom_root`: starts a tree with a root that declares the tree's input scope.
- `floating_window` (`ui/floating_window.hpp`): a frame dragged by its title, resized from its bottom-right grip and closed with **×**, with an optional **Split** button and a content box for DOM children. Every closable window uses it: the asset explorer, the inventory, Factions, Profiler, Logs, and the merged frame. Its frame declares the `window` scope, so Esc closes any of them through one binding (see docs/input.md).
  - Stacking: the game's windows (asset explorer, inventory, Factions) are stacked per tree. The one opened or pressed last is in front, each window `k_stack_step` (64) of depth above the one behind, from `k_stack_base` (100). The step is more than any window's content nests, so no window's text or backgrounds show through the window in front of it. The diagnostics windows keep fixed layers, because their canvases draw at fixed depths. Nodes that must cover every window, like the inventory's dragged item, use `k_above_stack`.
  - Maximizing: windows created with `wz_maximizable` (none since the menu pages replaced those windows) have a □ title button that fills the game's window and ▣ that restores the earlier size and place. While maximized the grip is hidden and the title does not drag.
- `menu_screen` (`ui/menu_screen.hpp`): the full-screen menu, above every window, owning the menu pages: `world_menu_page`, `multiplayer_menu_page`, `settings_menu_page` and the game data editor. Each page builds into the menu's content area; Settings also builds its sections into the navigation column.
- `settings_menu_page` (`ui/settings_menu_page.hpp`): Settings (F1, the menu or the HUD): its sections in the menu's navigation, a footer with Reset all, Revert, Apply and their questions, and the selected settings panel, which lays out its own columns. The graphics panel is one page; the control panel (`ui/control_settings_panel.hpp`) has a command list and a detail column. Each panel keeps its own draft; see docs/input.md. `ui/settings_window_widgets.hpp` holds the rows, captions and headings they share. A list item's leading slot (`dom_leading_slot`), for a folder arrow or a mark, comes from `ui/dom_widgets.hpp`.
- `dom_slider` (`ui/dom_slider.hpp`): a number dragged along a track, with a text field beside it and a row of buttons below, one for each of `recommended_values`; the button of the current value is selected. Dragging moves by `increment` within `range`. Typed values are clamped to `range` unless `wz_allow_override_range`, meant for gameplay options a player may push past the recommended range (a negative starting fund, health that drains); a value outside the track puts the thumb at its end. While typing, a usable value is reported at once; submitting or leaving the field clamps it or puts the last value back. `decimals` sets the shown and typed precision. The caller keeps the value and calls `sync` each frame, which also dims it.
- `dom_scroll_view` (`ui/dom_scroll_view.hpp`): like a Unity ScrollRect, a clipped viewport over a taller content box, with a scroll bar beside it. The wheel scrolls it while the pointer is over the viewport, and the track can be pressed and dragged. It needs a known height: a fixed height, or `flex_grow` in a column of known height. It keeps its offset when created again ([Refreshing and what survives it](#refreshing-and-what-survives-it)). The explorer and Settings lists use it. All rows are built; creating only the visible rows and reusing them is future work.
- `scroll_bar` (`ui/scroll_bar.hpp`): the scroll position, wheel steps, track dragging and thumb geometry behind `dom_scroll_view`, `dom_table`, the profiler lanes and the Logs pane.
- `dom_table` (`ui/dom_table.hpp`): a spreadsheet of fixed-width columns. The header row stays at the top while the rows scroll, and the leading frozen columns stay at the left while the others scroll sideways, with a horizontal scroll bar below; the wheel scrolls sideways over the header or that bar. After layout, every cell of a row is stretched to the row's height, and one-pixel lines separate cells and rows, two-pixel ones the header and the frozen columns. A cell lays its content out in a row. A free row has one box across the frozen columns and one across the others, for content wider than a cell. Like `dom_scroll_view` it needs a known height. The game data editor's columns view uses it.
- `dom_text_field` (`ui/dom_text_field.hpp`): a single-line text box like an HTML `<input>`. A click places the caret and a drag selects. While focused it declares the `text` scope, whose actions move the caret by character or word, extend the selection with Shift, delete, copy, cut, paste and submit (see docs/key_bindings.md). It takes typed text from `input::controls` and reports its caret there for the input method windows, scrolls to keep the caret in view, and limits the length in code points. A `filter` maps or drops each typed or pasted character, such as the seed field's hexadecimal digits. The text lives in the object, so rebuilding the nodes keeps it; key the box to keep focus. It needs the font atlas to measure.
- Layout and node features behind these:
  - `dom_style::wz_clip` (like a Unity RectMask2D) keeps descendants drawn inside the box.
  - In a column of known height, `flex_grow` children share the height that is left.
  - A row of known height stretches its auto-height children.
  - `on_wheel` bubbles from the hovered node like a click.
  - `on_press_within` runs on every ancestor of the pressed node when a press starts, before the click; a stacked window raises itself with it.
  - Hit testing (`ui/dom_hit_test.hpp`) returns the node drawn in front at the point: the largest `computed_depth`, as the depth test decides drawing, with the later-added of equal depths. A node is reached only through ancestors containing the point.
  - `on_layout` runs after each layout pass.
  - `key` names a node across rebuilds: when the focused node is destroyed, focus moves to the new node with the same key (`dom_key` hashes a name).
  - `focus_scope` is requested by the focus chain only while the node holds focus, so hovering one field does not take the keys of another.
  - `on_focused_input` runs on every interaction update while the node holds focus.
- `to_u32string`, `to_utf8`, `from_utf16` and `path_utf8` (`utils/utf8.hpp`): the text encodings. Malformed input becomes U+FFFD instead of throwing. Use `path_utf8` for a path shown or compared as text. The atlas covers the Basic Multilingual Plane; other code points draw as U+FFFD but are kept.

## Diagnostics

Logging and profiling share a per-thread index but have different synchronization. Logging writes to each thread's own file. Profiling has per-thread scope/event buffers guarded by a mutex and a shared controller for registration and global capture controls. Marker entry/exit takes the buffer mutex even while recording is disabled, because the active marked stack is retained for a later start. Neither profiling nor first-use log setup is a lock-free/zero-allocation guarantee.

### Perf

The profiler belongs to the executable. Pass `--perf-capture` to the client or server to start recording before world loading and worker startup. The executable stops an active capture and writes reports to the logs directory after destroying the session and joining its workers, on normal exit or exception unwinding. This includes the built-in server's final save and snapshot runtime job teardown.

Without `--perf-capture`, recording starts disabled. In the graphical client, **F6** starts a capture in the menu or gameplay. **F7** stops it immediately, writes reports, and opens the native timeline. **Ctrl+F8** toggles the timeline, and **F3** shows recording status.

The native timeline (`perf/timeline.hpp`) displays an immutable snapshot of the last stopped capture inside the game/menu, using the existing batched UI renderer and font atlas. It does not parse the exported JSON or inspect live worker buffers. Old snapshots remain valid while a new capture reuses producer buffers; inspection also works when file export fails.

The Logs pane opens alongside the Profiler. Scroll within Logs, or drag its scrollbar, to see older items. **×** on Logs hides it until the panes are next opened. Hovering an item within the displayed capture moves the timeline to its timestamp and marks the originating CPU thread. If the item falls within a captured scope of the same task or execution unit, the marker highlights that row. Drag either pane by its title and resize it from the bottom-right grip. Drop one title onto the other to merge them into a shared frame. **Split** restores the two frames.

- Wheel over the graph zooms around the cursor's time. Drag pans horizontally and vertically.
- Shift+wheel, wheel over thread labels, or the right scrollbar scrolls through thread lanes.
- Click a bar to retain its source location, inclusive/self time, context/task ids, and chunk data.
- **Depth − / + / All** changes the number of marked CPU stack levels displayed per thread, counting the outermost scope as level one. The default is All. GPU/queue rows, captured events, exports, and self times are unaffected; deeper CPU levels remain available by increasing the limit.
- Click a thread label to collapse/expand its lane. **C**, **G**, and **Q** toggle CPU, GPU, and queue lanes; queue lanes start hidden. GPU/async overlaps get separate rows, outside the CPU scope stack.
- **Home** fits the capture. **Ctrl+F8** toggles the panes from anywhere and **Esc** closes them while the pointer is over a pane, as does **×** in the Profiler title. The toolbar buttons (record, stop, fit, lane filters) trigger the same actions as their keys and show those keys. **F6** starts a new capture and hides the inspector.

Profiler and Logs float above the game and menu. The pointer acts on the panes within their bounds and keeps an active mouse gesture through release. While hovered, the panes win only the keys they use (Esc, Home, C, G, Q, Shift); other gameplay keys keep working. Input callbacks convert the pointer to framebuffer pixels, and the timeline converts that position to coordinates within its pane. Events are indexed by nesting row and time. Drawing skips offscreen rows and scopes already covered by a pixel; it reuses lane geometry until the view, filters, or lane layout changes. The footer counts pixel-merged scopes. Zooming in reveals their individual intervals; capture data is unchanged. Visible bars and readable labels have no fixed count cap. The renderer retains CPU batch storage between frames and sizes each frame slot's upload buffer to fit all geometry, growing it only after that slot's GPU fence completes. Native 16-pixel font sizes preserve the bitmap atlas's one-pixel strokes. Small windows use a compact fallback. The renderer waits for a frame slot's fence before exposing its writable UI upload ring, so drawing the inspector cannot overwrite UI vertices still in use by the GPU's previous submission. To profile the inspector itself, start a new capture with **F6**, reopen the previous snapshot with **Ctrl+F8**, interact with it, and stop with **F7**. The marked paths `profiler:timeline_update`, `profiler:timeline_lanes`, and `ui:submit` separate timeline updates, lane rebuilds, and UI preparation/upload.

`perf/capture.hpp` exposes `start_perf_capture(options)`, `stop_perf_capture()`, and `active_perf_capture_id()` for other callers, including headless tools. Stop returns paths and success/loss counts. Report basenames are `<capture_time>_perf_capture_<id>_<launch_time>_process_<pid>`, with local times as `YYYYMMDD-HHMMSS`:

- `.json`: one combined Chrome Trace Event Format timeline, suitable for Perfetto UI.
- `.csv`: accumulated marked paths across all threads, sorted by descending self time.
- `.threads.csv`: the same measurements separated by thread.

Tables contain kind, execution context, thread count, source location, calls, clipped calls, self/inclusive elapsed milliseconds, mean/max call duration, distinct execution units, and self milliseconds per unit. Paths are identified by the source location and label at **every** marked ancestor, so repeated labels do not collapse unrelated callers. CSV strings and trace metadata are escaped, including Windows paths, quotes, and control characters. Filter `kind=cpu` for computation paths, `wait` for marked blocking calls, and `task_queue` for submission-to-start latency. Durations are wall-clock elapsed time, including preemption, rather than measured CPU cycles. Worker totals can exceed capture duration because workers run concurrently. Parent inclusive totals overlap children; self time subtracts only direct marked children on that same thread.

CPU markers use only `std::source_location` at the marking call site. `perf_zone_cpu zone;` uses the function name; `perf_zone_cpu zone("label");` supplies a stable literal label. The CPU stack contains only explicit markers. There is no native stack capture or symbol resolution; cpptrace serves only [crash reports](build_system.md#crash-reports). Mark whole phases, not individual cells. Chunk coordinates, LOD, revision, and task metadata propagate to nested phases unless overridden.

`perf_execution_scope` maintains a scoped thread-local context (`frame`, `tick`, `async_task`, or `other`) and restores the previous context on exit, including exceptions. Worker submissions carry stable task names, source sites, unique task ids, priority, submission time/thread, and originating execution context. The worker records queue latency on separate async tracks and task execution on its CPU track. Queue spans are emitted when a task starts; pending tasks that never start during the capture have no queue span. Cross-thread task flow links preserve causality without inventing synchronous stack frames. Tick work keeps its enclosing frame id; async work keeps its originating frame/tick ids.

A short per-thread mutex protects the active marked stack and event buffer. Only first thread registration and global controls use the controller lock; thread naming also takes its buffer lock. Start adopts scopes already running on other threads; stop snapshots open scopes immediately without waiting for them to finish. Boundary scopes are clipped and labeled, and mean/max values for them describe only the observed interval. A restart adopts still-running scopes into the new session without carrying previous events over. Worker buffers survive thread exit until their current session is exported. The default capacity is 16,384 events per thread, configurable through `perf_capture_options`. Once full, new events are dropped while existing events still close correctly. Reports expose dropped counts and mark partial aggregate rows `truncated`; missing children can inflate a partial row's reported self time.

GPU timestamp queries record only for captured frames. Results carry their submitting session and frame context, are exported on separate GPU lanes, and cannot leak into a later capture. GPU/CPU alignment remains an approximation based on readback time. GPU submissions whose results have not been read back at stop are absent; stopping does not introduce a device-idle wait to collect them.

Smooth markers separate `mesh_sample_field`, `mesh_polygonize`, `mesh_finalize`, and `mesh_pack`. `prepare_task`/`prepare_streaming` contain worker cover selection, plan invalidation, and graph assembly; main-thread markers show snapshot admission, completions, and commits separately.

### Log
Each record carries its severity, domain, thread ID, execution context and timestamp. Severity includes `fatal_error` for terminating failures, `error` for failed operations, `warning`, `message`, `debug` and `trace`. Domain is `engine` or `gameplay`. Gameplay command results are recorded by the authority while applying commands. Producing and reading logs both prune the process-local history to five minutes and at most 2,048 items. The profiler and logger use the same monotonic clock, so correlation uses the recorded time even if the wall clock changes.

Messages use a fixed 8,192-byte stack buffer, truncating overlong lines, and each write calls `fflush`. Sink/path/run-ID initialization can allocate or fail; failed logging becomes a no-op. This aims to preserve messages across an ordinary process crash, not to provide power-loss durability or an OS-level `fsync` guarantee.

Log files use `<launch_time>_process_<pid>_thread_<n>.log`, with launch local time as `YYYYMMDD-HHMMSS`. Profiler filenames start with the capture time and carry the same `<launch_time>_process_<pid>` identifier, so names in a shared directory sort by time. Processes can share a log directory without overwriting one another; separate `RETRODRIVE_PATH_LOGS` directories still make server/client roles easier to browse.
