# Roadmap

Status: agreed. The order of implementation across the design docs. Each stage links to the doc that holds its details and its own finer order of work; stage numbers here are the ones those docs refer to.

## Principles

- **Tools before tuning.** The editor and the inspector come before the systems with the most numbers and state to tune and debug.
- **Ownership before property.** Factions change who owns vessels, characters and items, which touches every command and save; they come before more kinds of property are added.
- **Damage before failure.** Jams, bursts, overheating and leaking containers all end in damage, so the damage system comes before the machine stratum relies on it.
- **One network at a time.** Each machine network is finished, inspected and tuned before the next one is built on the shared solver.

## Stages

| Stage | Work | Details |
|---|---|---|
| R1 | **Game data editor (done).** Data patch manifests, a player-designated load order, per-field overrides and direct dependencies; data patch picker, tree by data patch or by catalog, record layers and editable layer columns, copy as new record or override, reflected field grid with the units and descriptions metadata hook, reference pickers, permanent record IDs with editor names and dependency aliases, live validation with errors at the field, engine reference notices, Save into the data patches opened for editing, Test. | [game_data.md](game_data.md#editor-built) |
| R2 | **Saves that survive data edits (dropped for now).** Until the game takes shape, a save loads only with the game data and build that wrote it; changed data or terrain would leave saved buildings and deposits with nothing sound to map onto. Migrating some player data may come later. | [game_data.md](game_data.md#multiplayer-and-saves) |
| R3 | **Object inspector and window modes.** The universal inspector below, with free properties and readouts and settings as gameplay colony jobs, reusing the editor's metadata hook and field widgets; window borders, and normal, borderless and pinned windows, so informational windows can become HUD. | [Object inspector](#object-inspector), [Window modes](#window-modes) |
| R4 | **Identity, factions and control (done).** Client key pairs proven by signed challenges and player profiles; factions, membership by invitation, ownership by faction, player characters with a per-player limit, NPC factions generated from the world seed with a monolith each, one-sided stances and opt-in PVP. Player faction characters exist in the data; commanding them waits for R13. | [Factions](#factions) |
| R5 | **Part storage and fixed crates (done).** | [furniture.md](furniture.md#order-of-work), steps 1 and 2 |
| R6 | **Damage.** Part and module damage, repair, destruction removing parts and connections mid-tick and splitting a vessel whose welds are broken; crate leaking. | [Damage](#damage) |
| R7 | **Machine stratum core.** `group_sim_circuit`, the network solve, cadence, sensors and triggers. | [simulation.md](simulation.md#machine-stratum) |
| R8 | **Shafts.** Members, gears, planetaries, clutches and brakes worked from lever seats, drag, torque ratings, jams. | [simulation.md](simulation.md#shafts-and-wheels-plan) |
| R9 | **Fluids, gas and heat.** Pipes, tanks, pumps, phases, layers, mixing, pipe walls and clogging, hydraulics, combustion and converters. | [simulation.md](simulation.md#fluids-plan) |
| R10 | **Power.** DC grids and batteries, then AC with frequency, motors and generators, transformers, converters. | [simulation.md](simulation.md#power-plan) |
| R11 | **Controllers and signal network.** Signal connections, sensors, logic, timers and PID as data; actuators. WebAssembly controllers follow scripting. | [simulation.md](simulation.md#machine-stratum), [game_data.md](game_data.md#scripting-with-webassembly) |
| R12 | **Wheels.** Jolt vehicle constraint with a controller fed by the shaft network. | [simulation.md](simulation.md#shafts-and-wheels-plan) |
| R13 | **Characters at work.** The character action state machine (its core built ahead, [character_action_state_machine.md](character_action_state_machine.md)), gameplay colony jobs including the inspector's readouts and settings, and commanding player faction characters. | [gameplay_colony_jobs.md](gameplay_colony_jobs.md), [inventory.md](inventory.md#requirements-not-built-yet) |
| R14 | **Loose, held and packed furniture**, and loose items. Loose items, and picking up a loose part as its item, are built ahead ([inventory.md](inventory.md#loose-items)). | [furniture.md](furniture.md#order-of-work), steps 3 to 5 |
| R15 | **Buildings and long lines.** Furniture in houses, docking ports, high-voltage DC links between groups. | [pipes_and_cables.md](pipes_and_cables.md#scope), [simulation.md](simulation.md#power-plan) |
| R16 | **Data patches and scripting.** Wasmtime patchers, data patch and world scripts. | [game_data.md](game_data.md#order-of-work), steps 3 to 6 |
| R17 | **NPC factions at large, and PVP combat.** NPC behaviour on gameplay colony jobs and AI, and what fighting between factions needs. | [Factions](#factions) |

Built ahead of R3: parametric corridors and joints, since damage, furniture, docking and wheels all build on how a vessel's bodies are laid out, then starting vessels from any part and foundations, which make buildings vessels with a static body ([construction.md](construction.md#order-of-work-for-structures)), then the core of the character action state machine, which walking, EVA, seats and extraction run on, and seats with seat kinds ([flight.md](flight.md#seats), step 1) ([character_action_state_machine.md](character_action_state_machine.md#order-of-work), step 1).

**Next (decided 2026-12-28):**

1. **Crafting**, the recipe catalog through the crafting table and furnace ([crafting.md](crafting.md#order-of-work), steps 1 to 3).
2. **Damage (R6)**, first from overheating, overpressure, over-tension and collision ([Damage](#damage)).
3. **The inspector (R3), showing full state for now.** Every object's complete state is shown live, without readouts by characters. Later, monitor screen parts show a dashboard of picked parts and picked states ([Object inspector](#object-inspector)).
4. **The machine stratum core (R7) and shafts (R8).**
5. **Views tied to characters (built 2026-12-31)**, every character having the awareness skills until skills exist ([Views and control](#views-and-control)).
6. **Powered machines (first version built 2027-01-01)**, before fluids: timed recipes, and a press and a lathe driven by the existing shafts or their own cranks ([crafting.md](crafting.md#powered-machines)); then wind, a windmill and an automatic excavator ([simulation.md](simulation.md#wind)). Liquids, heat and gas, then stills follow ([simulation.md](simulation.md#fluids-plan)).

Vanilla seats keep a small set of built-in behaviours; seat script hooks are deferred ([flight.md](flight.md#seats)).

Planned but not yet staged: the first material chains beyond crafting ([crafting.md](crafting.md)), construction from materials with dismantling and detaching ([construction.md](construction.md)) and loose trees outside interest ([natural_resources.md](natural_resources.md#planned)). Biomes are built ([natural_resources.md](natural_resources.md#biomes)).

Simulation phase 4 (lag and warp, [simulation.md](simulation.md#phases)) is needed once distant sites run unattended, at the latest with R15.

## Open investigations

- **Windows runs much slower than Linux, outside graphics** (reported 2026-12-23). The goal is Windows performance as good as Linux. The cause is not known. Suspects to rule out first:
  - **Memory allocation.** Nothing replaces the C runtime's `malloc`: Windows uses the process heap with its low-fragmentation buckets, Linux glibc with per-thread caches, and the two behave differently. Jolt's per-step temporary allocator and VMA cover only physics temporaries and GPU memory. If allocation shows up, fix the hot spots first (reuse, `reserve`, per-tick scratch areas), then consider mimalloc, which is the same on both platforms.
  - **Sleep and timer granularity.** The headless loops sleep 1 ms per pass, and the Windows default timer resolution makes short sleeps last up to about 15.6 ms.
  - **Build settings.** Game code compiles with the same flags on both (checked 2026-12-25), and Jolt now does too. Standard library debug checks remain to be compared.
  - **Method:** capture the same scenario on both platforms with `--perf-capture` and compare the profiler zones.

## Pending in-game testing

Built and checked headless, not yet seen in the game (added 2026-12-24):

- **Windmill and excavator** (added 2027-01-01). Beside a deposit, place two foundations next to each other; put a Windmill (Transmission) on the far one, whose head faces the wind already in the preview, and an Excavator (Industry) on the near one within 4 m of the deposit; join their sockets with a light shaft. The blades turn at the speed the inspector shows, the excavator's Digging row names the deposit, and its Output fills until you empty it. A vessel in flight drifts with the wind and turns into it; a landed one stays put.
- **Markers** (added 2027-01-01). Holding a shovel or pickaxe marks the deposits it works on within 300 m; Mark in Gameplay assets (F2) marks a vessel or character, with an arrow at the screen's edge when it is out of view; Show simulation groups sorts the same list into folders ([main.md](main.md#markers)).
- **Crafting** (added 2026-12-28). The inventory window's Crafting row lists the recipes; with white metal shards in the pockets, Craft makes a tool kit, then small crates, which land in the backpack or a cargo crate in reach; what is lacking shows under each recipe and refusals in the footer. The first material chain (added 2026-12-29): bare hands take loose stones, whose models show; a stone shovel digs white metal gravel and the status line names the tools a deposit needs; ore and coal smelt at a furnace into shards. Building from materials (added 2026-12-29): in a world without Free construction, the build hint shows what the previewed part takes from the nearest character within 10 m; a crafted small crate in the backpack places as a loose crate, a furnace builds from 30 stones, and a corridor's cost grows with its length.
- **Holding** (added 2026-12-29). Craft a belt, belt holsters and a basket from fiber; put a belt on the waist, holsters on its mounts and tools in them; 1 to 9 and Shift with them take tools in hand and the status line and inventory window show it; tools in the backpack's Main no longer work; carrying the basket keeps hands busy; dropped from Carried it stands on its own as a part (added 2026-12-29) and takes what the character extracts ([inventory.md](inventory.md#holding)).
- **Interaction panel** (added 2026-12-29). Walk up to seats, crates, loose items, deposits and trees: the panel beside the view's centre lists them nearest first, the aimed one picked; the wheel picks another row and F does it; gathering goes on until Stop gathering or a walking key; T, H and P are gone and the Helm pitches with T/G ([key_bindings.md](key_bindings.md#interaction-panel)).
- **Snapping off trees** (added 2026-12-29). With an empty main hand, stand within 2 m of a tree trunk: the interaction panel names the species and how many sticks and fiber are left; F snaps them off in turn into the pockets, then a basket set down nearby, until stopped; holding a tool says an empty main hand is needed ([natural_resources.md](natural_resources.md#extraction)).
- **Felling** (added 2026-12-29). Craft a stone axe, put it in a belt holster and take it in hand; beside a tree the panel offers Fell; the tree turns into a structure in its colours, F strikes the root until it falls away from the character, then Cut up on the crown and trunk gives sticks, fiber and wood chunks into the pockets, a basket, then piles where the part was; the tree no longer shows or blocks where it stood, also after a save and load ([natural_resources.md](natural_resources.md#felling-and-cutting-up)).
- **Damage** (added 2026-12-30). Fly or drop a vessel into terrain or another vessel faster than its parts' ratings (Frame 14 m/s, hull section 12, small crate 10, gas envelope 5; the inspector shows each part's `impact_rating`): struck parts show Damage in their tooltip, twice the rating destroys a part, what it stored falls out as piles and what hung on only through it flies off as its own vessel. Craft a stone hammer, keep it in the pockets, and Repair a damaged part from the panel.
- **Building from characters** (added 2026-12-31). In a new world (Debug free camera off), F2 shows the fixed view of the world spawn; Create character at the world spawn walks a new character there. B builds: aim with the pointer, or the crosshair while holding RMB; parts beyond 10 m are red and refused; aiming at the ground places a first part; T attaches a crate resting against a vessel and detaches parts. Sit at a helm and press V: the camera orbits the vessel and the helm keys still fly it. Stand outside vessels and press V: a free camera, held within 50 m; near a building (a foundation) B builds from it, within the character's reach. With Debug free camera on, the old free camera, B building anywhere, digging and Create character here work as before.
- **Shafts** (added 2026-12-30). Build a Hand crank, a Flywheel and a Clockwork spring (in Transmission) in a row with their sockets facing and join them with light shafts; take the crank's seat and hold D: the inspector's Turning row on the flywheel climbs toward 10 rad/s and the spring's Wound row grows; let go and the spring turns the flywheel back; the same after a save and load, and removing the crank leaves the flywheel turning. A Shaft propeller (in Propulsion) on the fast side of a Reduction gearbox whose slow side the crank turns spins about 25 rad/s and pushes a light vessel along its shaft with about 14 N at sea level; turned by the crank directly, it barely pushes. Wind a Clockwork spring through a Reduction gearbox's slow side for about half a minute: past 60 N·m its Damage climbs until it breaks and its shaft goes with it. Only the windmill is drawn turning yet, and a shaft's wear shows nowhere.
- **Object inspector** (added 2026-12-30). Ctrl+LMB on a part, a loose crate, another character, a monolith, your own character zoomed out, a stack in the inventory window and a stack row in a tooltip: the Inspect window lists Summary, State and Properties; clicking a row's circle adds it to or removes it from that kind of object's hover tooltip, which keeps the choice after a restart; positions change live as things move, arrows collapse and expand rows, a field's description shows on hover, and Esc or the close button closes it. Its rows were checked headless; the window was not.
- **Carrying, throwing and the quick bar** (added 2026-12-30). The basket shows as an open box, closed with a cap once it holds anything; carried, it shows in front of the chest, and in first person low in front of the view; tools in hand show as orange rods. G sets it down, held longer throws it farther. The quick bar at the bottom lists the quick items and the hands holding them, the key hints above it. The inventory window's navigation keeps a one-item slot on its item's row (Waist · Belt); the interaction panel keeps an object's interactions together when its name wraps and marks the picked row by colour only; its rows take the axe or let go of the tool in hand first, list what is in hand first and show gathering progress.
- **Loose items** (added 2026-12-29). Dragging a stack out of the inventory window drops it ahead of the character as a brown cube sized to it; P on it, or on a loose small crate, picks it up, and the status line names what is aimed at. Under the world page's Dropped items rule, try piles, one per stack, and one per item with a few hundred stones to feel what that many vessels cost ([inventory.md](inventory.md#loose-items)).
- **Flight** (added 2026-12-28). The helm's keys, propellers, buoyancy from the burner, drag and control surfaces on an airship ([flight.md](flight.md)).
- **Character action states** (added 2026-12-27). Walking, jumping, EVA, seats and hand extraction feel as before; F3 shows Idle + Walking, Extracting + Floating, Seated and so on for the focused character.
- **Biome tree.** Red dunes and Rust crags as 1024 m patches inside Rust barrens up close; distant terrain beyond about 32 km shows Rust barrens instead ([natural_resources.md](natural_resources.md#biome-tree)).
- **Biome climate.** Snow on warm peaks, snowy cold areas with bare valleys, next to no snow in hot places; every biome border zig-zags, climate borders as staircases of about 1 km roughened down to 64 m, with rare spills of a biome into the wrong climate ([natural_resources.md](natural_resources.md#regions-pick-and-colour)).
- **One temperature in kelvin.** The air temperature on the HUD matches the biome climate row of the debug panel on the ground, and falls about 11.7 K per km as a vessel climbs.
- **Debug panel as a spreadsheet.** Columns line up, numbers right-aligned, the panel width fits the noise band rows; the Biome climate row names the biome under the camera.
- **Game data editor, Biomes catalog.** The `parent` picker (Add, Remove, Go to) and temperature ranges in kelvin; a broken tree shows its error at the field.
- **Multiplayer page.**
- **Full-screen menu.** The main menu and the in-game menu (F10) fill the screen with navigation on the left; Settings swaps the navigation for its sections with Back; the game data editor fills the screen once opened and returns with Menu or Esc; Pause while open stops a local world; Esc closes windows one at a time and never opens the menu; F8 to F11 do nothing.
- **Standing trees.** Forests in Olive moor, firs in Slate fields and Snow, spires in Mauve wastes, thorn bushes in Rust crags; none on steep slopes, in caves or under overhangs. Blocks appear nearest first without hitches, and distant forested ground turns the crowns' colour with no gap between drawn trees and tinted ground ([natural_resources.md](natural_resources.md#trees)).
- **Tree collision.** A character walks into a trunk and stops; a vessel flying low through a forest hits trunks, even where it is too high to wake terrain colliders; crowns do not collide.
- **No terrain holes while digging.** Digging near chunk faces no longer opens holes into the void for a moment (confirmed); watch that streaming still keeps up while flying fast. Brief holes where chunks change LOD near the surface remain a known minor problem ([main.md](main.md#in-game)).
- **Game data editor, Tree species catalog.** Species fields, the biome `trees` list and `tree_density`, and their errors at the field.

## Object inspector

A formal standard for inspecting any object in the game, in the manner of Oxygen Not Included, except that knowing an object's state and changing its settings take a character's effort, as operating parts does ([flight.md](flight.md#seats)).

- **Every object is inspectable:** parts, part modules, connections, characters, loose objects, items, deposits, and later buildings.
- **Properties and state are separate.** Properties are what the object is, from its data records: mass, ratings, capacities. State is what is happening to it now: temperature, speed, contents, damage, the module's mode. The window shows them in separate sections.
- **Properties are free.** The inspector shows every property of any object, with no character involved.
- **Readouts.** Each state field is a readout. The player marks readouts in the inspector, which issues a gameplay colony job: a character goes to the object and reads them. The inspector then shows each value read and when it was read; a readout nobody has read shows no value.
- **Readings live in their modules.** A reading is module state, kept with the module on the authority and saved with the world, and every player inspecting the module sees it. A part with several modules shows each module's readouts separately.
- **Settings.** Changing a setting in the inspector, such as a valve's opening or a module's mode, issues a gameplay colony job for a character to go and change it. Nothing in the inspector changes an object directly.
- **Electronics.** Later, electronics upgrades let a readout show its live value in the inspector without a character. What an upgrade takes is decided with sensors and the signal network (R7, R11).
- **Before R13.** Until characters work over time, these gameplay colony jobs are the degenerate kind ([gameplay_colony_jobs.md](gameplay_colony_jobs.md#preview-reserve-late-fulfillment)): the focused character reads or changes an object within reach, at once.
- **The inspector window** is a floating window with an object's complete information, opened by selecting the object.
- **Pinned fields.** In the inspector window the player marks the fields they care about for each kind of object. While the pointer rests on an object, its hover tooltip shows just those fields, for fast interaction: properties, and readouts as last read or live. Pins are saved with the player's settings.
- **Generic by construction.** Property fields come from reflection and the same metadata hook the editor uses (names, units, descriptions). Each kind of state supplies its readouts the same way, so a new module needs no inspector code.
- **On the wire.** Properties come from the game data every client has. Readout values come from the authority, which sends only what a character has read or electronics report.
- **Built (2026-12-30).** Ctrl+LMB (`general.inspect`, for `game.inspect` and `ui.inspect`) inspects the part, character or monolith under the pointer, or under the crosshair while looking, and over a window whatever the element under the pointer shows, such as a stack in the inventory window or in a tooltip; the focused character only while the camera is outside it. One window, replaced by each object inspected, lists every field in three sections:
  - **Summary**, what the hover tooltip showed before: kind and mass, contents with each stack inspectable, owner and stances, and so on.
  - **State**, live from the snapshot the client displays (decided 2026-12-30), so fields only the authority keeps, such as gathering and core drill progress or carry support debt, are not shown. A part shows itself, what it stores, its vessel and the vessel's layout; a character itself and its inventories by name; a monolith itself and its faction; an item its stack.
  - **Properties**, from the data records: the part's, the item's or the character's actor record, with units and descriptions (on hover) from the notes the game data editor shows.
  - **Generic.** `inspector_rows` walks any type the serial layer writes, in declaration order and without the members it skips, so a new module or state field shows without inspector code. Record references show the record's name and ID; list items are named by their name or first record reference. Lists of more than 8 items and list items start collapsed, the rest expanded; clicking a row with an arrow toggles it, and the choice holds for that field of every object inspected after. Values change in place; the rows are rebuilt only when fields appear, vanish, or are toggled. An object gone from view shows as Gone.
- **Hover tooltips are the light inspector (decided 2026-12-30).** Instead of a panel fixed on screen, pinned fields show in the hover tooltip, under the object's title: each row of the inspector has a pin, kept per kind of object (part, character, monolith, item) in `inspector_settings.json` with the player's settings. By default the Summary rows are pinned, so the tooltip reads as before; pinning a group shows what it holds as expanded in the inspector. Tooltips end with the inspect keys.
- **For now (decided 2026-12-28)** the inspector shows every object's full state, live, with no readouts, gameplay colony jobs or pins. Later, **monitor screen parts** show a dashboard of the parts and states a player picks; readouts by characters come with them.
- **Show all state (cheat).** A world game rule, `wz_inspector_shows_all_state`, off by default and changeable before loading, makes every readout live for every player, for tuning and debugging (see Principles).

## Window modes

Windows get a border, and informational windows can be turned into HUD. Not built: the floating windows lack what the modes need (see Prerequisites).

- **Border.** A normal window has a border around its frame, so it stands apart from what is behind it.
- **Three modes**, for informational windows such as the inspector, the pinned fields panel, vessel status and the profiler; Settings and the Game Data Editor are full-screen menu pages instead.
  - **Normal:** border, title bar with its buttons, background and resize grip, as today.
  - **Borderless:** no border, title bar or background; only the content shows, over the world. It can still be moved and stays clickable.
  - **Pinned:** borderless and locked in place. It becomes HUD: the pointer passes through it to whatever is behind, it never takes hover, clicks, the wheel or keys, and gameplay input works over it. Ctrl+Shift+left click on it unlocks it, back to borderless; that is a rebindable action, as every key is (docs/input.md).
- **Stacking.** Normal and borderless windows stack as windows do now, raised by opening and pressing. Pinned windows draw with the HUD, behind every window, and are never raised.
- **Saved.** Each window's mode, place and size are saved with the player's settings, per kind of window, so a HUD made of pinned windows comes back next time.
- **Prerequisites.**
  - Moving a window without its title bar.
  - The unlock action matched against the rectangles of pinned windows, since hit testing no longer reaches them.
  - A saved layout per kind of window, which windows don't keep yet beyond the session.
  - Text that stays readable over the world without a background, such as an outline or shadow.
- **Open questions.**
  - How a borderless window returns to normal without its title bar: the unlock chord again, a control shown while hovering it, or a key.
  - Whether a pinned window can be partly transparent rather than fully, and whether its opacity is a setting.
  - Whether pinned windows hide while menus or editing windows are open.

## Views and control

Decided 2026-12-31. Before, any player could take a free spectator camera, follow any vessel, or build their faction's vessels with a detached camera. These change:

- **Views belong to characters.** Every view and control mode tied to a vessel goes: observing a vessel and building one with a detached camera. What remains is controlling a character, on foot or in a seat.
- **Building from the character.** Build mode looks through the character's view; parts are placed within the character's reach and line of sight, as repair and gathering already are.
- **Awareness skills** are the exceptions, each a skill of the controlled character:
  - **Vessel awareness:** while the character is at a helm, an orbit view of its vessel.
  - **Battlefield awareness:** a detached free camera while controlling the character outside vessels and the player's buildings.
  - **Colony management:** the same inside the player colony, and the only way to build with the camera detached. The colony is the area near the faction's own buildings, the vessels with a static body.
- **Tethered.** A detached camera stays within a fixed distance of its character, so the world cannot be scouted without going there.
- **Free spectator as a host debug option,** off by default and never offered in a normal game, for testing and debugging.
- **Every character has the awareness skills until skills exist (decided 2026-12-31).** The views ask one place whether a character has them, so a skill system can answer later.
- **Building reach (decided 2026-12-31).** Without the debug free camera, the server refuses every building command unless one of the player's characters is within its build reach of the work, also when building from the colony camera. New characters appear at a world spawn, on the ground the NPC monoliths stand on.
- **Built (2026-12-31).** The world option Debug free camera, off by default, replaces Spectating and building and keeps all it allowed: the free camera, building anywhere, creating vessels, characters and items at the camera, and digging and filling terrain. Gameplay assets offers the fixed view of the world spawn (or the debug free camera), Walk on your characters and creating a character; the views of vessels are gone. B builds while walking, from the eyes within the character's 10 m build reach, the crosshair aiming while looking; building works on the aimed vessel of the faction, a new vessel's first part where no vessel is aimed, and T attaches an aimed loose part to the faction's vessel it rests against or detaches a part. V at a helm orbits its vessel while the seat keys still fly it; V outside every vessel flies a free camera tethered at 50 m, which builds within 100 m of the faction's buildings. Checked headless without the debug free camera: a character created 1 km above the spawn stands 0.6 m from it after 2 s; a new vessel 60 m away and removing a part 60 m away are refused, one 3 m away is built; digging, spawning items and removing a vessel are refused. Not run in the GUI.
- **Open questions.** How skills are gained, kept and shown; whether the tether (50 m) and the colony distance (100 m) are right; which seats count as a helm beyond those that command a vessel.

## Factions

The game is mostly cooperative against the environment and NPC factions, with player against player allowed.

- **A faction** owns vessels, buildings, furniture and items. Players belong to one faction; a faction can have several players. NPC factions are generated at random from the world seed, as terrain and deposits are; player factions are world state.
- **Membership (built).** A new player profile founds its own faction, named after the profile. A member invites another player, who joins by accepting. Leaving founds a new faction of one; a faction's last member cannot leave, so its property always has a member. When the last member joins another faction, the vessels of the old faction come along. A player faction with no members and no property is removed.
- **Player characters (built)** are the characters a player plays as, directly, in first person, flying vessels from their helms. Each belongs to one player and to that player's faction, and moves with the player between factions. A player may have up to the world option `limit_count_player_character_base` (3 by default). Only that player controls them.
- **Player faction characters** belong to the faction but to no player. Players of the faction command them through gameplay colony jobs, including telling them to sleep, but never play as them. The data allows them; none are created before R13.
- **Stances (built)** are one-sided: each faction regards each other faction as allied, neutral or hostile, whatever the other thinks of it. Until combat (R17), a stance decides access: a faction's vessels' seats are for its members and for the factions it marks allied. PVP is a player faction hostile to another; the world option `wz_player_versus_player`, off by default, allows it. NPC factions may always be marked hostile.
- **Ownership (built).** Vessels belong to a faction, and every member may take their seats and build them, so a loose crate, a one-part vessel, belongs to the faction of whoever started it.
- **NPC factions (built)** number three to five per world, named from the seed. Until static buildings exist, each marks its presence with a monolith: a slab on the ground nearest the world origin, on the side facing it, collidable and shown with its owner and stances in its tooltip. Monoliths become NPC buildings once static buildings exist (R15).

**Identity**

- **Key pairs (built).** A client generates an Ed25519 key once and keeps it in its config; it uses the same key on every server. Joining, it proves the key by signing a challenge from the server, so the private key never leaves the client.
- **Profiles (built).** The client also names a profile, a string, per entry on the Multiplayer page or with `--player-profile`. The public key and the profile name together are a player profile in a server's saved world, so one key can hold several profiles on one server.
- **Library:** Monocypher, two portable C files with standard Ed25519, rather than the much larger libsodium.
- **Later**, the key may be issued by Steam instead of generated.
- **Later: encrypted hosts**, in the manner of HTTPS. A host may have a domain name and a certificate key. Its unencrypted endpoint tells joining clients whether it also offers an encrypted one; `host_status` is the natural place to say so. Clients use encryption when offered but do not require it, unless a client setting insists. Until then the transport is unencrypted, which suits trusted playtest networks.
- **Fewer launch options (built).** Modes are subcommands, each accepting only its own options; paths are environment variables; players join from the Multiplayer page, a server list with saved remote hosts and their status.

## Damage

Two kinds: part damage and module damage. A part contains its modules.

- **Part damage** is structural: impacts, explosions, extreme heat. It weakens and then breaches the part, letting contents leak, and finally disintegrates it, removing it from the structure. Parts welded only through it come loose as a new vessel. Storage furniture loses integrity at a capped rate ([furniture.md](furniture.md#damage-planned-with-the-damage-system)).
- **Debris.** Small debris can't be dismantled: it is collected as items. Large debris is a vessel of one or more parts, dismantled in place.
- **Module damage** is functional: overheating, overspeed, overload, running outside a rated band, wear. It lowers a module's performance and then stops it, without harming the part around it, and is repaired in place. A part whose structure is badly damaged also stops its modules.
- **Pipes, cables and shafts** take part damage: they have no modules. A pipe bursts past its pressure rating and a shaft snaps past its torque rating; once broken, the connection is removed, splitting its network.
- **Character health** is separate and belongs with factions and combat.
- **First causes (decided 2026-12-28):** overheating, overpressure, over-tension and collision. Over-tension is a shaft past its torque rating, and later a cable or rope pulled too hard (decided 2026-12-30); it comes with shafts. Overheating and overpressure come with fluids, gas and heat (R9).
- **First step (decided 2026-12-30), before shafts so their ratings have something to break:**
  - **Collision.** Each part record has a rated impact speed. A hit whose speed along the contact exceeds it adds damage growing with the square of the excess, so parts of one kind survive the same speed whatever they weigh.
  - **Destruction.** A part whose damage reaches 1 is removed with its connections, what it stored falls out as loose items, and parts held on only through it come loose as vessels of their own. Debris items come later.
  - **Repair** is by hand and free for now: a character holding a stone hammer works on a damaged part until its damage is gone. Repair materials come with construction from materials.
  - Module damage waits for causes that touch modules alone: overspeed and overload with shafts, heat with R9.
- **Built (2026-12-30): collision and destruction.** Each part record's `impact_rating` (m/s; 0 for loose items piles and tree parts, which take none). Jolt reports each contact as it begins with its approach speed along the normal; the bodies' parts nearest the contact points take `((speed − rating) / rating)²` once per tick, the worst of a hit's contacts, in a serial pass after the groups step so loose pieces take vessel identities in a fixed order. A part reaching 1 is destroyed: the largest piece still welded together keeps the vessel, ties going to the lowest part ID, and each other piece becomes a vessel with the poses, motion, stored items and hinge targets of its parts and the seats' characters; at the vessel limit the other pieces are destroyed too. What the destroyed parts stored lies in loose items piles where the part was. Damage shows in the inspector's Summary and part tooltips. Checked headless: frames meeting at 21 m/s both take 0.25; a frame at 30 m/s destroys the hull section between a frame and another hull section, which comes loose; a small crate struck at 30 m/s spills its coal.
- **Built (2026-12-30): repair.** An item with a `repairing` module is a hammer: the stone hammer (item 153, recipe 154 by hand from a stone, a plant fiber and a wood stick, small enough for the pockets) has 2 m reach and takes 0.05 damage off a stroke, one a second, so a half destroyed part takes 10 s. The interaction panel offers Repair on a damaged part that is not for cutting up, taking a quick hammer first; it gathers on a `repaired_part` target until no damage is left. Checked headless: a frame saved at 0.5 has 0.25 after 5 s and none after 11 s, and the character stops.
