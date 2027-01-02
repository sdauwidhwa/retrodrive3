# Game data, editor and scripting

How game data becomes editable by players and data patches, and how WebAssembly scripts run. Game data as records, data patches with overrides, the editor and the WebAssembly runtime are implemented; the rest is a plan.

## Current state

- **Files.** A data patch is a directory under `data/` named by its ID, with a `manifest.json` and one file per catalog. The vanilla game is the data patch `vanilla_000`: `data/vanilla_000/{connections,parts,items,actors,deposit_resources,biomes,tree_species,character_action_states,seat_kinds,crafting_environments,recipes,mixture_components,alloys}.json` hold every pipe, cable and shaft kind, part, item, actor inventory layout, deposit resource, biome, tree species, character action state, seat kind, crafting environment, recipe, mixture component and alloy. `RETRODRIVE_PATH_DATA` names the directories searched for data patches. The build copies none; development runs set it to the checkout's `data`, and the release packager puts it beside the executables. Each file is a JSON array of records, read strictly: an unknown field, an unknown enum name or module type, a malformed or duplicate ID, an unknown alias, or a dangling reference stops loading with a message naming the record.
- **Loading per game.** A game loads its data patches when it is created, loaded or joined (`gameplay/game_content.hpp`): a new game the patches chosen in New World (or with `--data-patch`), a loaded game the patches its save names, in the saved load order, and a joining client the server's. A world's data patches and their order are fixed when it is created; Load World shows them read-only. The files are read and compiled every time. A running game never sees later edits to the files. The loaded content becomes the process's active game data until the next game loads; earlier content stays in memory, so nothing reading it can be left dangling.
- **Records in code.** `structure_part_definition`, `item_definition`, `actor_definition`, `deposit_resource_definition`, `biome_definition` and `tree_species_definition` are plain aggregates. `part_kind`, `item_kind`, `deposit_resource`, `biome` and `tree_species` are `catalog_index` types over `uint16_t`.
- **Code relies on** the character walker (actor inventories) of `vanilla_000`, named by the number constants in `engine_records` (`gameplay/game_content.hpp`). Loading fails without them. The headless checks look records up by editor name (`find_record_by_editor_name`).
- **Modules.** Parts have `thruster`, `seat`, `core_drill`, `gearbox`, `compartment`, `foundation`, `gameplay_container`, `lifting_gas_envelope`, `burner`, `control_surface`, `shaft_propeller`, `excavator`, `crafting_environment`, `part_item` (the category of the part's item) and `choppable` (the work an axe needs and what it yields, [natural_resources.md](natural_resources.md#felling-and-cutting-up)) modules (a `gameplay_container` may give `fill_steps`, pieces drawn as it fills, [furniture.md](furniture.md#fill-steps)); items have `hand_extractor`, `crafting_environment`, `holdable` (grip and length, required on held items) and `chopping` (an axe's reach and strokes). The reach and pace of hand extraction and drilling are module fields; a hand extractor lists the deposit resources it works on, and the character's `bare_hands` is one too. The character's `build_reach` bounds how far from it a part it pays for may be placed.
- **Sockets.** Parts list sockets that reference connection kinds; see [pipes_and_cables.md](pipes_and_cables.md).
- **Actors.** `actors.json` gives each actor its mass and inventories; the character also its walking speed and acceleration, jump speed, EVA thrust, seat and inventory reach, and the root of its action states. Seat kinds are records of their own (`seat_kinds.json`).
- **Durations are in seconds**, such as a drill's or extractor's `seconds_per_unit`, so data holds at any tick rate. Engine settings such as the tick rate and limits are world options, not game data ([main.md](main.md#menu)).
- **Shapes.** A part's `shape` holds its convex pieces as vertex and face lists, or names a shape kind built into the engine, such as a corridor, a cube, a cylinder or a tree crown, whose pieces and mounts follow each part's parameters ([construction.md](construction.md#parametric-parts)). Pieces taken from glTF meshes will be another way to fill `shape`; everything else reads the resolved pieces. Its `appearance` (colour, metalness, roughness) stands in for glTF materials.
- **Saves.** A checkpoint starts with a header holding its data patches, its content hash and a summary (options, tick, counts), so the save list needs no game data. Loading a save loads its data patches and refuses to continue if their content hash differs from the saved one. This stays so until the game takes shape (see [Multiplayer and saves](#multiplayer-and-saves)).
- **Join.** The server answers an accepted `hello` with `game_data_offer`: its load order and content hash. The client uses game data it already has when the hash matches, first the active data (always the case in a local game), then its download cache; otherwise it asks for the data patches, which the server sends one message each before `welcome`. The client merges and compiles them like local files, refuses them unless they compile to the offered hash, and caches them in `<cache>/data_patches/<content hash>/<data patch>/` (default `cwd/cache`). A downloaded patch never mixes with the local data directories, and nothing removes old cache entries yet. A data patch must stay under the 2 MB message limit to be sent.
- **Several patches.** Built as described in [Data patches and overrides](#data-patches-and-overrides) (`gameplay/data_patch.hpp`). The headless run checks that rewriting `vanilla_000` changes no byte, that an override merges field by field, and that a dependency's records are written under its alias and read back unchanged.
- **JSON.** Enums are written by name (numbers are still read), maps keyed by text are objects, variants whose alternatives name a `serial_tag` are objects with a `"type"` member, and `serial::readable_json` lays data files out one member per line.

## Goals

- **One binary.** The game data editor opens from the main menu of the normal client. Players should be able to look inside the game and start a data patch without installing anything.
- **Two editing models.** Like the StarCraft II editor, every definition is a record with typed fields that a generic editor can show. Like xEdit, the editor shows how every loaded data patch changes each record, field by field, and which change wins.
- **Data patches and batched patches.** A data patch can change single fields by hand, or run a script over the data at load time ("every hull part 20% lighter").
- **No cost in the simulation.** Strings, patch layers and editor metadata exist only while loading. Ticks see dense arrays indexed by small integers, as they did with enums.
- **WebAssembly for code.** The same runtime runs data patch and world scripts, patchers among them, and player vessel and building controllers.

## Terms

| Term | Meaning |
|---|---|
| catalog | All records of one type: parts, items, actors, deposit resources, biomes, tree species, character action states, seat kinds, crafting environments, recipes, mixture components, alloys and so on |
| record | One definition, a reflected C++ aggregate such as `structure_part_definition` |
| data patch | A directory of records (and later scripts) with an ID of `a-z`, `0-9` and `_`. Official ones are `vanilla_000`, `vanilla_001` and so on |
| record ID | A record's permanent identity, `<data patch>:<number>`, e.g. `vanilla_000:2`. See [Record IDs](#record-ids) |
| editor name | A record's renamable name, unique within its data patch and catalog, e.g. `main_engine`. Lowercase ASCII letters, digits, `_` and `.`; never referenced |
| index | A record's position in its compiled catalog. Valid for one game data only |
| game data | The compiled catalogs of a game's data patches, in load order; immutable once loaded (`compiled_game_content`) |
| content hash | A hash of the game data, used to check that saves and peers agree |

## Records and catalogs

- A record type is an ordinary aggregate, read and written by the existing reflection serializer (`src/utils/serial`). No per-type parsing or editor code.
- **Behaviour stays code.** Data selects and tunes behaviour; it can't invent new behaviour. New behaviour comes from WebAssembly scripts or from a game update.
- **Parts and part modules are strictly separate.** A part is the physical piece: shape, mass, mounts and sockets. A part module is one behaviour: a drill, a tank, a converter. A part record lists its modules as tagged entries, so a data patch makes a second drill by adding a part record with a drill module, and code looks for modules instead of testing kinds.
- **Module lifecycle.** The part drives its modules: they set up their connections when a character installs the part, when the game loads it, and when it is enabled. During ticks they apply any update that follows from their state. Setup runs in a fixed order so results don't depend on timing.
- **Modules are plain structs plus simulation functions**, not a class hierarchy. Categories such as prop, jet or rocket exist only as editor templates, records with sensible values filled in, so a hybrid needs no new code.
- **Record types are catalogs.** Each catalog holds one record type with a fixed set of fields: parts, connection kinds (pipes, cables, shafts), items, actors, deposit resources, biomes, tree species, character action states ([character_action_state_machine.md](character_action_state_machine.md)) and seat kinds ([flight.md](flight.md#seats)). They play the role of xEdit's record signatures (ARMO, WEAP) and StarCraft II's data types (unit, ability, upgrade, effect). Within a type, optional members and module lists vary what a record holds: a part with a gearbox module, an item with a hand extractor, an actor with walker capabilities, much as a StarCraft II effect picks its class.
- **References** between records (a deposit resource's item) are record IDs in files and become typed indices when the data is compiled. A dangling reference is an error that names both records. The reference's type names its catalog, so the editor's picker lists only records of that type.
- Editor metadata comes from an ADL hook next to the type, in the style of `serial_valid`: `game_data_notes(const T*)` lists a unit and a description per member (`src/gameplay/game_data_note.hpp`). It is never stored in the compiled records. There are no recommended ranges; the checks reject only what the engine cannot run.

## Engine references

Every record type has an `engine_hardcoded_referenced` text, empty unless engine code names the record by its record ID. Then it says where and why, so whoever edits or deletes the record knows the code depends on it. Agents maintain it by hand in the JSON when code starts or stops naming a record.

- Only the definition holds it. An override that changes it is rejected, the editor shows it read-only as an "Engine reference" notice, and Copy as new record clears it on the copy.
- The records the engine requires (the character walker and the Loose items part) must have it; compiling fails otherwise. Records code uses when present (the build palette's first part) have it too.
- Records named only by the headless development checks are not marked.

## Record IDs and indices

- **Compiling** a game's data: read every data patch in load order, merge the overrides, number each catalog's records in the order they first appear, resolve references, validate.
- **Same everywhere.** Numbering depends only on the data patches and their order. Two machines with the same patches get the same indices and the same content hash. Adding a patch never renumbers the records of earlier ones.
- **Typed indices.** `catalog_index<Record>` is a strong type over `uint16_t`. Loading fails if a catalog outgrows it. A tick reads `content.parts[index]`, which costs the same as the enum tables did.
- **Lookup by record ID or editor name** is for loading, joining, tools and editing, never for a tick.

## Record IDs

As in xEdit, a record's identity never names its data patch inside that patch's own files, so a data patch can be renamed by changing only manifests (`gameplay/data_patch.hpp`):

- **Permanent number.** A record is identified by its data patch and a number from 1, unique within that data patch, never changed and never reused. One number space covers all catalogs of a data patch, so a data patch and a number name any record without its catalog. The manifest's `next_record_number` is the next free number, so deleting the newest record does not free its number for an old save to misread. A definition numbered at or past it is rejected.
- **Editor name.** Each record also has an `editor_name`, like xEdit's EditorID: unique within its data patch and catalog, shown in the tree and pickers, freely renamable. Nothing references it. Only the definition sets it; an override that changes it is rejected. A record's identity cannot be renamed.
- **Files.** A data patch's own records are bare numbers (`"id": 12`, `"item": 33`). Another data patch's records go through the alias the manifest gives each dependency: `"dependencies": {"base": "vanilla_000"}`, then `"base:4"`. A dependency the editor adds takes its ID as alias. Removing or reordering dependencies changes nothing else, and renaming a data patch changes one line in each dependent's manifest. A reference left empty is `null`.
- **Everywhere else** an ID is `<data patch>:<number>`: merging, the editor, compiling, the wire and saves. Reading a file expands numbers and aliases; writing translates back, walking each entry by its record type to find the IDs. Engine code names vanilla records by the constants in `engine_records`.
- **No performance reason for dense numbers.** Ticks and messages use the compiled `catalog_index`, numbered densely per catalog however the files number records. File numbers are only matched while compiling, once per game load, and deletions and merging would break density anyway.

## Data patches and overrides

- **Official patches.** The game ships `vanilla_000`. Updates do not change published patches; they add `vanilla_001`, `vanilla_002` and so on, which override and add records. A player who insists on an older version can leave newer patches out of a game; making that convenient is later work.
- **Player patches** live beside them. JSON because the serializer already reads it, it diffs well in version control, and the editor writes it.
- **Manifest.** `manifest.json` holds a display name, the dependencies by alias and the next record number. The ID is the directory name. A version is planned.
- **Root.** `vanilla_000` is the root: every load order starts with it, and the code relies on some of its records.
- **Load order is designated by the player**, in the editor and in the world. Nothing sorts it automatically. A data patch must load after each of its dependencies; loading refuses otherwise.
- **Dependencies are direct.** A data patch may reference and override only its own records and those of the data patches it lists, not their dependencies. This is checked for every reference the patch's file writes; a file can only name a dependency through its alias anyway. Indices are numbered when the game data compiles.
- **Entries.** An entry whose ID names its own data patch defines a record and holds every member. Any other entry overrides an earlier record and holds only the members it changes: objects, optional values and module types of the same kind recursively, anything else whole. Later patches win member by member, so two patches that change different fields of one record don't conflict.
- **Lists in overrides** are written whole and must keep their length. Adding and removing list entries in an override, for example by key, is undecided.
- **Unknown fields are errors** in data patch files, unlike in saves, so typos show up instead of silently doing nothing.

## Multiplayer and saves

- **Join.** The server sends its data patches to joining clients (built, see [Current state](#current-state)). Scripts and assets come later; assets are larger and wait longer.
- **Wire.** Messages carry indices. Both sides compiled the same data, so no translation is needed.
- **Saves are discarded, not carried over.** A checkpoint loads only in the build that wrote it and only with the same game data (content hash). Carrying a world to changed data has no sound answer while terrain, placement and parts still change: what becomes of a building whose ground moved, or of a deposit whose placement rule changed. Until the game takes shape, old saves are refused. Letting players migrate some of their data (vessels, inventories) may come later.

## Editor

- **Entry.** "Game Data Editor" on the main menu, inside the normal client and built from the existing DOM UI (`ui/game_data_editor`).
- **Layout.**
  - Left: a tree with a filter.
  - Middle: the fields of one data patch's layer of a record.
  - Right, planned: a preview where one exists (part geometry, item icon), through an offscreen render view.
- **Fields.** Widgets come from reflection and the metadata hook: numbers with units and ranges (the existing slider), text, enums, vectors, lists, and reference pickers that search the target catalog.
- **Writing.** Edits go to the data patches opened for editing. Only fields that differ from the layers below are written.
- **Validation.** Compiling runs after every edit, and errors appear next to the fields that caused them.
- **Testing.** "Test" starts a local game with the edited patches. Edits apply when the test game restarts, since a game loads its data when it starts. Hot reload into a running game comes later.
- **Batched patches.** Patcher scripts (below) run at their data patch's position in load order. Their output shows in the layer columns like any other patch, so a player can see exactly what a patcher changed.

### Editor (built)

- **Choosing data patches.** The editor opens on a list of the data patches found in the data directories, in load order, as in xEdit:
  - "Load" and "Edit" per data patch, and Up and Down to set the load order. The root always loads first.
  - "Create" adds a new data patch that depends on the root. It is written to the first data directory when saved.
  - "Open" loads the chosen patches. A dependency that does not load earlier stops it with a message.
  - The choice and order are not remembered: each session starts by picking them again.
- **Tree.** Toggles between two views:
  - by data patch: data patch, catalog, then the patch's records and overrides;
  - by catalog: catalog, record, then each data patch that touches it. An item with children has an arrow (▸ closed, ▾ open); clicking the arrow shows or hides them without selecting the item. Every record has the same icon (▤), whatever its catalog, so records stay apart from the items that group them, including the folders of in-game categories planned for the tree. Records are labelled by editor name; the filter also matches display names and IDs. Selecting a data patch shows its manifest: the display name, the earlier patches it depends on as toggles, aliases that differ from the patch ID, and the next record number.
- **Record layer.** One data patch's view of a record: its definition with the overrides of the patches it depends on, directly or not, and its own entry. It also shows:
  - every data patch that touches the record, the last of which wins;
  - fields this layer changes marked, with Revert;
  - fields of data patches not opened for editing as plain text. The ID is fixed. The editor name is edited in definitions and fixed in overrides, and overrides' lists have no Add or Remove.
- **Records.** "Copy as new record into" and "Copy as override into" a data patch opened for editing. Both add the dependency the copy needs when that patch loads later in the order. "New record" from a catalog. A new record or copy takes the data patch's next record number, and its editor name gets a numeric suffix if the patch already uses it. "Delete record" or "Remove override" after a second click.
- **Fields.** Built from the record type by reflection:
  - numbers and text as text boxes;
  - enums and variant alternatives as rows of buttons;
  - vectors (glm) as one box per component;
  - optional members with Add and Remove;
  - lists with Add and Remove per entry, and an arrow before the label that shows or hides the entries. Deep or long lists start collapsed.
  - references as a button with the record's editor name. Clicking it opens a filterable list of the records of that catalog the data patch may refer to: its own and its dependencies'. Records of other data patches loading earlier are listed too; choosing one adds the dependency. "Go to" opens the referenced record.
- **Columns.** "View: Columns" shows every data patch touching the record side by side, in load order, one row per field, as in xEdit. It is a table (`dom_table`) whose header row of data patches stays at the top, and whose Field and Type columns stay at the left while the data patch columns scroll sideways. The type names the field's data type: `bool`, `int32`, `uint8`, `float32`, `text`, `enum` and the enum's name, `reference to` a catalog, `float32[3]` for a vector, `optional`, `list of`, `variant`, or the name of a structure, followed by its unit. A list's field has an arrow that shows or hides its entries.
  - cells a data patch sets are shaded, and the value that wins is teal;
  - red marks a field set by two data patches where the later does not depend on the earlier, directly or not: the later wins without knowing of the earlier;
  - cells of data patches opened for editing are edited in place, including optional members and module types; an edit updates what later columns inherit. Enums and module types show their value until clicked. Lists are resized, and records copied or deleted, in the layer view.
  - Clicking a data patch's header opens its layer.
  - A reference cell's record list opens in a row below, starting under its column.
- **Checking.** Every edit merges and compiles all open data patches again. The footer shows the first problem, and the record it names is marked in the tree. Checks name the field at fault (`game_data_error` in `src/gameplay/game_data_error.hpp`): the message appears beside that field, and the rows containing it are marked, in both views. A text box that holds no number is marked beside it and leaves the value unchanged.
- **Test.** Starts an unsaved local world with the open data patches, compiled in memory. "Main menu" in the game returns to the editor with the edits still held.
- **Save.** Writes each edited data patch opened for editing into the directory it was read from. To change the vanilla data, open `vanilla_000` for editing; it saves directly into it. A new data patch is created in the first `RETRODRIVE_PATH_DATA` directory. Development runs set it to the checkout's `data`, so saves land in the source tree.
- **Canonical form.** Files are written one member per line; definitions with every member, defaults included. Saving unedited data patches leaves the files byte for byte unchanged, which the headless run checks.
- **Not yet.**
  - Showing every problem at once. Checking stops at the first, which is enough for now; more checks come later.
  - An optional tree of folders by in-game category, like a directory tree, holding the records.
  - Previews.
  - Adding and removing list entries in overrides.

## Scripting with WebAssembly

### Runtime

Built: `webassembly_module` (`webassembly/webassembly_runtime.hpp`) compiles a module once and runs an export in a fresh instance per call, with host functions as imports. CTest's `webassembly` test checks imports, fuel, the memory limit, canonical NaNs and traps. Host functions read and write the calling module's memory with bounds checks and charge fuel for their own work. [Scripts](#scripts-built) are its first use in the game.

- **Wasmtime** 52.0.1, its official prebuilt C library for Windows and Linux x64, fetched by CMake with its SHA-256 and linked statically.
- **Deterministic configuration:**
  - Cranelift native compilation with NaN canonicalization.
  - Fuel metering rather than epochs, so a budget cuts a script off at the same instruction on every machine.
  - Threads, relaxed SIMD and other nondeterministic proposals disabled.
  - A memory limit per instance.
- **Plain core modules, no WASI:** no clock, files, network or randomness except what the game provides.
- **Players.** Scripts see a player as a player profile: the client's public key followed by its profile name, so by default different profiles are different players. A script that drops the profile part gets the key alone and can tell which profiles one client holds on the server.
- **Interface.** Scripts import a narrow, versioned set of functions from a `retrodrive` module, using only integers and floats. A C header is the SDK; Rust, Zig, C and C++ can all use it. The component model is not used: Wasmtime is its only full implementation, and it adds a second interface layer to maintain.

### Kinds of script

A script is one module. The functions it exports decide what it does; where it comes from decides who chose it.

| Hook | Runs | Sees | Example |
|---|---|---|---|
| patcher (planned) | Once, while game data compiles, at its data patch's position in load order; data patch scripts only | Records of the layers below it, read and write | Scale every hull part's density |
| commands and events | On the authority: chat commands (built), game events and a fixed cadence (planned) | Game state through host APIs, as granted | A community server's economy or rules, a turret's seat |
| controller | In `tick_game_logic`, at the controller cadence when a trigger is pending (see [simulation.md](simulation.md)) | Its circuit's sensors and actuators, and its vessel's data | Hover hold, door sequencing, a drill rig cycle |

Replicas never run scripts other than patchers; they receive results as they receive any state. In a single-player game the in-process authority runs them.

### Scripts (built)

Chat commands are the firing test; data patch scripts and world scripts run through one host (`gameplay/script_host.hpp`).

- **Two places, one system.** A script is a `.wasm` file in a data patch's `scripts/` folder or in the world's `server_scripts/` folder, beside `world.bin`. Both follow the same rules for files, hooks, the SDK, permissions and faults. The file name is 1 to 32 of `a-z`, `0-9` and `_`, at most 16 MiB. A world script is named by its file name, a data patch's as `<data patch>:<file name>`. Scripts load with the world: the data patches' in load order, then the world's, each folder by file name. A file that is not a valid module is left out and logged.
- **Who chose them.** The server owner chooses the world's data patches and puts world scripts in its folder: written themselves, compiled from source they trust, or modules from someone they may not trust.
- **Hooks.** A script's exports name what it handles: `retrodrive_command` now; game events and patchers later. Behaviour per record will be chosen by data, the record naming the script, for example a seat kind behaviour `{"script": "<data patch>:<name>"}`; seats come late, since vanilla seats keep built-in behaviours and later forward their inputs to signals ([flight.md](flight.md#seats)).
- **Everything stacks.** Every script handling a hook runs, the data patches' in load order, then the world's: a `hello` in a data patch and another in the world both answer `/hello`. How a later data patch or a community server intercepts, alters or stacks onto an earlier data patch's scripts is [open](#open-questions).
- **Permissions.** A script reads no game information until it is granted. The world's `server_scripts/permissions.json` holds every grant by script name, for example `{"factions": ["read_factions"], "my_patch:factions": ["read_factions"]}`.
  - A data patch asks for its scripts in its own `scripts/permissions.json`, by file name, in the same form.
  - Creating a world grants what its data patches ask for and writes it there. New World lists the requests above Create; `create-saved-game --data-patch` and a headless server creating its world log them.
  - A loaded world keeps its grants: a data patch updated to ask for more gets nothing new until the owner adds it. Changes to the file apply when the world loads again.
  - A host API whose permission is missing stops the call, and the caller is told which permission is needed and under which name it is granted.
- **Invoking.** Every player may invoke every command by typing `/name arguments` in chat. `/` alone lists the commands. Authentication is the script's business: it gets the caller as a player profile (see [Players](#runtime)) and decides what to allow. Commands share chat's rate limit and run while the server handles chat, between ticks.
- **Host API** (`sdk/include/retrodrive.h`): the export `retrodrive_command`; `retrodrive_caller` (`<public key hex>/<profile>`) and `retrodrive_arguments` fill a buffer; `retrodrive_reply` sends a chat line to the caller alone and `retrodrive_broadcast` to everyone, as server lines, at most 8 lines a call; `retrodrive_player_faction_count` needs `read_factions`.
- **Faults.** A trap, running out of fuel or an invalid chat line discards every line of that script's call, disables it until the world loads again, logs it and tells the caller. The other scripts of the command still run.
- **Not yet.** Data patch scripts are not sent to joining clients and do not count in the content hash, since only the authority runs them; patchers will need both. An unsaved world, such as the editor's Test, runs no scripts.
- **Examples.** `sdk/examples/hello.cpp` broadcasts "Hello, <profile>!" and the arguments; `sdk/examples/factions.cpp` broadcasts the number of player factions. The build compiles them with the reflection clang into `sdk_examples/` beside the executables, and the headless simulation puts them in a data patch and in a saved world and runs them through chat.

### State and concurrency

- **All persistent state is host data** reached through host APIs. The game decides how API calls map to its own data. A module's linear memory is scratch: the game may reuse an instance or create a new one at any time. So checkpoints save no script memory, and a script update needs no memory migration.
- **Event scripts run one at a time.** Scripts handling game events (a hit, a kill, a craft) run after every simulation group has stepped, one handler at a time in a fixed order. They read and write the whole world directly and see each change at once, their own included, so a chain lightning that hops again on every kill is a plain loop. Nothing runs beside them, so there are no races or locks, and every machine gets the same result. Factorio runs its mods the same way. The price is one core: a mod doing heavy work every tick slows the tick for everyone.
- **Controllers run in parallel**, each on the thread stepping its simulation group. A controller reads and writes its own vessel directly and reaches other vessels only by radio messages, delivered the next tick in a fixed order.
- **No threads in a module.** Parallelism comes only from controllers in different groups.
- **Nothing blocks.** No host API waits for a lock, another thread or another script, so scripts cannot deadlock.
- **Budgets.** Each call has a fuel budget. Wasmtime counts instructions in the compiled code and checks the count at every function entry and loop iteration; when it runs out, the call traps at the same instruction on every machine. Time inside host functions is not counted, so each host API charges fuel for its work. Wall-clock limits (Wasmtime's epochs) would stop scripts at different points on different machines and are not used. A call that runs out or traps changes nothing: host APIs log what each write replaced and put it back, so a chain lightning stopped halfway leaves no half-dead targets. The script is marked faulted. The fault shows in the HUD for controllers and in the editor for data patches.

### Host interface

- **Buffers belong to the script.** To receive an array, a script passes a buffer and its capacity; the host fills what fits and returns the count it needed, and the script calls again with a larger buffer if that was more. To hand over an array, the script writes it into its own memory and passes its address and length; the host copies it out and validates it.
- **Nothing is mapped into a module's memory.** Linear memory has no read-only pages, so a script could overwrite anything mapped there, and access is checked per object, not per memory region. The host copies data in during a call; a large read-only table may be copied once when the instance is created.
- **No call leaves anything open**, so a trap at any point leaves no half-finished state in the host.

### Authoring

- **Mods ship `.wasm` only.** The game never compiles a script it received from another player or a data patch; it only runs it. Compiling is more dangerous than running a sandboxed module.
- **Shipped compiler.** Packages include the reflection compiler's `clang` and `wasm-ld` with clang's own headers in `compiler/`, and the SDK header in `sdk/include/retrodrive.h`. `scripts/build_reflection_toolchain.py` builds them; `scripts/package_release.py` ships them. Any other compiler targeting wasm32 works too.
- **Rust (planned).** The game looks for `rustc` and `cargo` on the system. When they are missing it points the player to https://www.google.com/search?q=how+to+install+rust+and+cargo; when present it helps run them for `wasm32-unknown-unknown` and adds the SDK.

Scripts are written outside the game in any language that compiles to WebAssembly, then placed in a data patch's `scripts/` folder or a world's `server_scripts/` folder. Player controllers start the same way: the editor loads a `.wasm` file and shows which game functions it imports and which entry points it exports. A built-in language that compiles inside the game is later work; until then, controllers without code (PID, timers, logic gates) stay as data in circuits.

### Safety

What scripts made by other players must never do, and what the game promises instead:

- **No stolen secrets, no tracking.** A script has no files, network, clock or system calls of its own, only the host APIs, so it cannot read the client key or other files, or send anything that reveals who plays.
- **No freezes.** Fuel ends endless loops and runaway recursion, and no host API waits, so scripts cannot deadlock. A faulted script is disabled and the game goes on.
- **Slowness is visible.** A mod may slow the game down, but the game names the script and data patch that took the time.
- **Mods do not trip over each other easily.** Each data patch's scripts see only their own files and keep their host data under their own data patch; event handlers run in load order; a fault disables only the faulting script.

How:

- **Isolation.** A script reaches nothing but the host APIs.
- **Access.** Host APIs check every object against what the script may see; a controller sees only what its vessel can sense, and hidden things are never copied in.
- **Files.** A patcher reads only inside its own data patch, whose files count in the content hash, so every machine reads the same. A world script reads inside its own folder, or wherever the server operator allows. Controllers read no files.
- **Limits.** Module size, instance memory and fuel are limited.
- **Server choice.** On a community server, the server operator chooses which data patches and scripts run. Players' controller modules are checked against the same limits before the authority accepts them.

## Order of work

1. **Catalogs (done).** Record IDs, typed indices, compile, link and validate; parts, items, actor inventories and deposit resources in `vanilla_000` with identical values; part and item modules replace the kind tests; game data loaded per game; content hash in checkpoints and the join handshake. The data was dumped from the former C++ tables, and every headless simulation hash stayed the same.
2. **Saves and join.** [Record IDs](#record-ids) and the server sending its data patches to joining clients are built. Saves surviving data edits are dropped for now ([Multiplayer and saves](#multiplayer-and-saves)).
3. **Data patches (built).** Manifests, selection and load order, per-field overrides, choosing them for a new world.
4. **Editor (built, see [above](#editor-built)).** Main menu entry, record tree, layer view, writing to the data patches opened for editing, live validation with errors at the field, test games, layer columns, reference pickers. Previews are left.
5. **Wasmtime (built), then patchers.** The runtime and the shipped compiler come first. Load-time scripts need neither concurrency nor budgets per tick.
6. **Scripts.** The firing test is built ([Scripts](#scripts-built)): chat commands run scripts from data patches and the world's folder, with permissions asked for by data patches and granted by the owner, proving the shipped compiler, loading, host APIs, permissions and faults. Then game events and a cadence, more host APIs and the concurrency rules above.
7. **Controllers.** Once the machine stratum and `group_sim_circuit` exist.
8. **Later.**
   - The server sends scripts and assets on join.
   - Migrating some player data from old saves.
   - Record inheritance (a record defaults to a parent's fields, as in StarCraft II).
   - Hot reload in test sessions.
   - An in-game controller language.

## Open questions

- **Propulsion as a power chain.** Three conversions: fuel to shaft power, shaft power to thrust, fuel to thrust. Air serves twice, as reaction mass and as acid agent. See [simulation.md](simulation.md#gas-and-heat-plan); shafts are a lumped state there.
- **Part shapes from glTF.** How a glTF mesh maps to convex pieces: one piece per mesh node, or hulls computed from a collision mesh. Collision stays convex.
- **One active game data per process.** Index validation (`serial_valid`) and some caches read the active game data, so a process runs one game at a time. Every game data loaded stays in memory until the process ends; that is small now but grows with each game started.
- **Binary data patch files.** Combining a data patch's catalogs into one binary JSON file waits until AI agents have another way to read and edit data patches; until then text JSON serves agents, diffs and the round-trip check.
- **Inventory categories** are still a bit mask (`categories: 7`) in the data; the editor should show them as names.
- **Script interception.** How a later data patch or a community server intercepts, alters or stacks onto the scripts of an earlier data patch, for example replacing one command or wrapping a seat behaviour. For now every script of a hook runs, in load order, then the world's.
- **Server-sent scripts.** Whether world scripts on a community server should be downloadable for players to inspect, as part of the "look inside the game" goal.

## Sources

- [Wasmtime: deterministic execution](https://docs.wasmtime.dev/examples-deterministic-wasm-execution.html)
- [Wasmtime 45.0.0 release notes](https://github.com/bytecodealliance/wasmtime/releases/tag/v45.0.0)
- [NEAR: replacing its contract VM with Wasmtime](https://blog.nearone.org/research/2026/07/01/replacing-nears-contract-vm-with-wasmtime.html)
- [WAMR releases (interpreter instruction metering)](https://github.com/bytecodealliance/wasm-micro-runtime/releases), [WAMR build options](https://github.com/bytecodealliance/wasm-micro-runtime/blob/main/doc/build_wamr.md)
