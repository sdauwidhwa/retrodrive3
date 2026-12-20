# Game data, editor and scripting

How game data becomes editable by players and mods, and how WebAssembly scripts run. This is a plan; none of it exists yet.

## Goals

- **One binary.** The game data editor opens from the main menu of the normal client. Players should be able to look inside the game and start a mod without installing anything.
- **Two editing models.** Like the StarCraft II editor, every definition is a record with typed fields that a generic editor can show. Like xEdit, the editor shows how every loaded mod changes each record, field by field, and which change wins.
- **Data patches and batched patches.** A mod can change single fields by hand, or run a script over the data at load time ("every hull part 20% lighter").
- **No cost in the simulation.** Strings, mod layers and editor metadata exist only while loading. Ticks see dense arrays indexed by small integers, as they do with today's enums.
- **WebAssembly for code.** The same runtime runs mod scripts, community server scripts and player vessel and building controllers.

## Terms

| Term | Meaning |
|---|---|
| catalog | All records of one type: parts, items, inventories, deposit resources, later materials, recipes and so on |
| record | One definition, a reflected C++ aggregate such as `structure_part_definition` |
| string ID | A record's permanent name, `<mod>:<name>`, e.g. `core:main_engine`. Lowercase ASCII letters, digits, `_` and `.` |
| index | A record's position in its compiled catalog. Valid for one content set only |
| mod | A directory of records, patches and scripts with a manifest. The base game is the mod `core` |
| content set | The ordered list of loaded mods |
| compiled content | The merged, linked and validated catalogs of a content set; immutable once built |
| content hash | A hash of the compiled content, used to check that two machines agree |

## Records and catalogs

- A record type is an ordinary aggregate, read and written by the existing reflection serializer (`src/serial`). No per-type parsing or editor code.
- What becomes data first: `structure_part_definition`, `item_definition`, `inventory_definition` and the deposit resources. Their current values move to `data/core` unchanged.
- **Behaviour stays code.** Data selects and tunes behaviour; it can't invent new behaviour. New behaviour comes from WebAssembly scripts or from a game update.
- **Parts and part modules are strictly separate.** A part is the physical piece: shape, mass, mounts and sockets. A part module is one behaviour: a drill, a tank, a converter. A part record lists its modules, so a mod makes a second drill by adding a part record with a drill module. Code that now tests `kind == part_kind::core_drill` instead looks for the module.
- **Module lifecycle.** The part drives its modules: they set up their connections when a character installs the part, when the game loads it, and when it is enabled. During ticks they apply any update that follows from their state. Setup runs in a fixed order so results don't depend on timing.
- **Modules are plain structs plus simulation functions**, not a class hierarchy. Categories such as prop, jet or rocket exist only as editor templates, records with sensible values filled in, so a hybrid needs no new code. Today every engine already shares one thrust path in `carry_simulation.cpp`; how propulsion splits into modules is an open question below.
- **References** between records (an item's inventories, a deposit resource's item) are string IDs in files and become typed indices when content is compiled. A dangling reference is a compile error that names both records.
- Editor metadata (units, ranges, descriptions, which catalog a reference points into) comes from an ADL hook next to the type, in the style of `serial_valid`. It is never stored in the compiled records.

## String IDs and indices

- **Compiling** a content set: read every mod in load order, merge the patches, sort each catalog by string ID, give each record its position as its index, resolve references, validate.
- **Same everywhere.** Sorting makes indices depend only on the content, not on file order or thread timing. Two machines with the same content set get the same indices and the same content hash.
- **Typed indices.** `catalog_index<part_catalog>` is a strong type over `uint16_t` or `uint32_t` (chosen per catalog). Compiling fails if a catalog outgrows its width. A tick reads `content.parts[index]`, which costs the same as today's `part_definition(kind)`.
- **The enums go.** `part_kind`, `item_kind` and `deposit_resource` become typed indices. Their "append only, saves store the number" rule moves to string IDs.
- **Lookup by string** is a sorted table used when loading, joining and editing, never during a tick.

## Mods and overrides

- **Layout.** `data/core/` ships with the game. Player mods live in `mods/<mod>/` with a `manifest.json` (ID, version, display name, dependencies) and one JSON file per catalog. JSON because the serializer already reads it, it diffs well in version control, and the editor writes it.
- **Load order.** Dependencies first; otherwise the player's mod list.
- **Per-field overrides.** A mod's entry for an existing record lists only the fields it changes. Later mods win field by field. Lists change by adding or removing entries by key, not by position. Two mods that change different fields of one record don't conflict.
- **Unknown fields are errors** in mod files, unlike in saves, so typos show up in the editor instead of silently doing nothing.
- **Cache.** Compiled content is cached in binary by content hash, so a repeat start skips JSON parsing.

## Multiplayer and saves

- **Join.** `hello` carries the content hash. The server rejects a client whose hash differs and lists the mods and versions it needs. At first, players install mods themselves. Later the server sends data and scripts on join; assets are larger and wait longer.
- **Wire.** Messages carry indices. Both sides compiled the same content, so no translation is needed.
- **Saves.** A checkpoint stores, per catalog, the string IDs it uses once in a table, and stores indices into that table. Loading maps them to the current indices, so changed fields simply take effect and added mods don't disturb the save.
- **Removed IDs.** For now a save that uses an ID missing from the current content refuses to load and lists the missing IDs. Later, loading removes what uses a removed ID (an item stack, a part and its welded children) without breaking the rest of the save.
- **Build rule unchanged.** A checkpoint still loads only in the build that wrote it until saves get format versioning. That is a separate piece of work.

## Editor

- **Entry.** "Game data editor" on the main menu, inside the normal client and built from the existing DOM UI.
- **Layout.**
  - Left: catalogs and records, with a filter.
  - Middle: the record's fields. One column per mod that touches it and a final "result" column, coloured by conflict as in xEdit.
  - Right: a preview where one exists (part geometry, item icon), through an offscreen render view.
- **Fields.** Widgets come from reflection and the metadata hook: numbers with units and ranges (the existing slider), text, enums, vectors, lists, and reference pickers that search the target catalog.
- **Writing.** Edits go to one active mod, which must be a player mod, never `core`. Only fields that differ from the layers below are written.
- **Validation.** Compiling runs after every edit, and errors appear next to the fields that caused them.
- **Testing.** "Test" starts a local session with the edited content set. Edits apply when the test session restarts. Hot reload into a running session comes later.
- **Batched patches.** Patcher scripts (below) run at their mod's position in load order. Their output shows in the layer columns like any other mod, so a player can see exactly what a patcher changed.

## Scripting with WebAssembly

### Runtime

- **Wasmtime**, at a pinned version, using its official prebuilt C library for Windows and Linux x64.
- **Deterministic configuration:**
  - Cranelift native compilation with NaN canonicalization.
  - Fuel metering rather than epochs, so a budget cuts a script off at the same instruction on every machine.
  - Threads, relaxed SIMD and other nondeterministic proposals disabled.
  - A memory limit per instance.
- **Plain core modules, no WASI:** no clock, files, network or randomness except what the game provides.
- **Interface.** Scripts import a narrow, versioned set of functions from a `retrodrive` module, using only integers and floats. A C header is the SDK; Rust, Zig, C and C++ can all use it. The component model is not used: Wasmtime is its only full implementation, and it adds a second interface layer to maintain.

### Kinds of script

| Kind | Runs | Sees | Example |
|---|---|---|---|
| patcher | Once, while content compiles, at its mod's position in load order | Records of the layers below it, read and write | Scale every hull part's density |
| server script | On the authority, on game events and at a fixed cadence | Game state through host APIs | A community server's economy or rules |
| controller | In `tick_game_logic`, at the controller cadence when a trigger is pending (see [simulation.md](simulation.md)) | Its circuit's sensors and actuators, and its vessel's data | Hover hold, door sequencing, a drill rig cycle |

Replicas never run server scripts or controllers; they receive results as they receive any state. In a single-player game the in-process authority runs them.

### State and concurrency

- **All persistent state is host data** reached through host APIs. The game decides how API calls map to its own data. A module's linear memory is scratch: the game may reuse an instance or create a new one at any time. So checkpoints save no script memory, and a mod update needs no memory migration.
- **Parallel runs.** Scripts run as runtime jobs in parallel, normally on the thread stepping their simulation group.
- **Data in the caller's group** is accessed directly.
- **Data elsewhere.** A call that touches data owned by another group is dispatched to that group's owner, and the caller blocks until it answers.
- **Same results serial or parallel.** The owner answers reads from the state at the start of the tick. Writes are queued and applied at the tick barrier in a fixed order: by script instance, then by call order. Without this, which blocked call is served first would change results between runs.
- **Budgets.** Each call has a fuel budget. A script that runs out or traps has its queued writes discarded and is marked faulted. The fault shows in the HUD for controllers and in the editor for mods.

### Authoring

Patchers and server scripts are written outside the game in any language that compiles to WebAssembly, then placed in a mod. Player controllers start the same way: the editor loads a `.wasm` file and shows which game functions it imports and which entry points it exports. A built-in language that compiles inside the game is later work; until then, controllers without code (PID, timers, logic gates) stay as data in circuits.

### Safety

- **Isolation.** A script reaches nothing but the host APIs.
- **Limits.** Module size, instance memory and fuel are limited.
- **Server choice.** On a community server, the server operator chooses which mods and scripts run. Players' controller modules are checked against the same limits before the authority accepts them.

## Order of work

1. **Catalogs.**
   - String IDs, typed indices, compile, link and validate.
   - Move parts, items, inventories and deposit resources into `data/core` with identical values.
   - Part modules replace the kind tests.
   - A headless check that the compiled `core` content gives the same simulation hashes as today.
2. **Saves and join.** String ID tables in checkpoints, refusal on missing IDs, content hash in `hello`.
3. **Mods.** Manifests, load order, per-field overrides, the compiled content cache.
4. **Editor.** Main menu entry, record tree, layered field grid, writing to the active mod, live validation, test sessions.
5. **Wasmtime and patchers.** Load-time scripts need neither concurrency nor budgets per tick, so they are the simplest first use.
6. **Server scripts.** Host APIs, the concurrency rules above, faults.
7. **Controllers.** Once the machine stratum and `group_sim_circuit` exist.
8. **Later.**
   - The server sends data and scripts on join.
   - Save repair for removed IDs.
   - Record inheritance (a record defaults to a parent's fields, as in StarCraft II).
   - Hot reload in test sessions.
   - An in-game controller language.

## Open questions

- **Propulsion as a power chain.** Three conversions: fuel to shaft power, shaft power to thrust, fuel to thrust. Air serves twice, as reaction mass and as acid agent. The proposal, with lightweight gas and heat, is in [simulation.md](simulation.md#gas-and-heat-plan).
- **Part shapes as data.** Convex pieces are now built in C++ (`structure.cpp`). As data they could be vertex lists hulled at compile time, or meshes referenced from glTF. Either way collision stays convex.
- **Validating indices.** Indices arriving over the wire need the active catalog's size to validate. The `serial_valid` hook has no context argument now, so decoding needs a way to reach the session's compiled content.
- **Server-sent scripts.** Whether server scripts on a community server should be downloadable for players to inspect, as part of the "look inside the game" goal.

## Sources

- [Wasmtime: deterministic execution](https://docs.wasmtime.dev/examples-deterministic-wasm-execution.html)
- [Wasmtime 45.0.0 release notes](https://github.com/bytecodealliance/wasmtime/releases/tag/v45.0.0)
- [NEAR: replacing its contract VM with Wasmtime](https://blog.nearone.org/research/2026/07/01/replacing-nears-contract-vm-with-wasmtime.html)
- [WAMR releases (interpreter instruction metering)](https://github.com/bytecodealliance/wasm-micro-runtime/releases), [WAMR build options](https://github.com/bytecodealliance/wasm-micro-runtime/blob/main/doc/build_wamr.md)
