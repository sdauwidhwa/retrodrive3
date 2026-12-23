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
| R2 | **Saves that survive data edits.** ID tables in checkpoints built on the permanent record IDs, refusal only on missing IDs, so tuning doesn't invalidate saved worlds. | [game_data.md](game_data.md#record-ids), [step 2](game_data.md#order-of-work) |
| R3 | **Object inspector and window modes.** The universal inspector below, reusing the editor's metadata hook and field widgets; window borders, and normal, borderless and pinned windows, so informational windows can become HUD. | [Object inspector](#object-inspector), [Window modes](#window-modes) |
| R4 | **Identity, factions and control.** Client key pairs and player profiles; factions, membership, ownership by faction, player characters and player faction characters, NPC factions generated from the world seed, relations and opt-in PVP. Commanding faction characters waits for R13. | [Factions](#factions) |
| R5 | **Part storage and fixed crates.** | [furniture.md](furniture.md#order-of-work), steps 1 and 2 |
| R6 | **Damage.** Part and module damage, repair, destruction removing parts and connections mid-tick and splitting a vessel whose welds are broken; crate leaking. | [Damage](#damage) |
| R7 | **Machine stratum core.** `group_sim_circuit`, the network solve, cadence, sensors and triggers. | [simulation.md](simulation.md#machine-stratum) |
| R8 | **Shafts.** Members, gears, planetaries, clutches and brakes worked from lever stations, drag, torque ratings, jams. | [simulation.md](simulation.md#shafts-and-wheels-plan) |
| R9 | **Fluids, gas and heat.** Pipes, tanks, pumps, phases, layers, mixing, pipe walls and clogging, hydraulics, combustion and converters. | [simulation.md](simulation.md#fluids-plan) |
| R10 | **Power.** DC grids and batteries, then AC with frequency, motors and generators, transformers, converters. | [simulation.md](simulation.md#power-plan) |
| R11 | **Controllers and signal network.** Signal connections, sensors, logic, timers and PID as data; actuators. WebAssembly controllers follow scripting. | [simulation.md](simulation.md#machine-stratum), [game_data.md](game_data.md#scripting-with-webassembly) |
| R12 | **Wheels.** Jolt vehicle constraint with a controller fed by the shaft network. | [simulation.md](simulation.md#shafts-and-wheels-plan) |
| R13 | **Characters at work.** The character action state machine, gameplay colony jobs, and commanding player faction characters. | [jobs.md](jobs.md), [inventory.md](inventory.md#requirements-not-built-yet) |
| R14 | **Loose, held and packed furniture**, and loose items. | [furniture.md](furniture.md#order-of-work), steps 3 to 5 |
| R15 | **Buildings and long lines.** Structures fixed to terrain, furniture in houses, docking ports, high-voltage DC links between groups. | [pipes_and_cables.md](pipes_and_cables.md#scope), [simulation.md](simulation.md#high-voltage-dc-links-between-groups) |
| R16 | **Data patches and scripting.** Wasmtime patchers, server scripts. | [game_data.md](game_data.md#order-of-work), steps 3 to 6 |
| R17 | **NPC factions at large, and PVP combat.** NPC behaviour on gameplay colony jobs and AI, and what fighting between factions needs. | [Factions](#factions) |

Planned but not yet staged: crafting and the first material chains ([crafting.md](crafting.md)), construction from materials with dismantling and detaching ([construction.md](construction.md)), and trees with biomes ([resources.md](resources.md#planned-sources)).

Simulation phase 4 (lag and warp, [simulation.md](simulation.md#phases)) is needed once distant sites run unattended, at the latest with R15.

## Object inspector

A formal standard for inspecting any object in the game, in the manner of Oxygen Not Included.

- **Every object is inspectable:** parts, part modules, connections, characters, loose objects, items, deposits, and later buildings.
- **Properties and state are separate.** Properties are what the object is, from its data records: mass, ratings, capacities. State is what is happening to it now: temperature, speed, contents, damage, the module's mode. The window shows them in separate sections.
- **The inspector window** is a floating window with an object's complete information, opened by selecting the object.
- **Pinned fields.** In the inspector window the player marks the fields they care about for each kind of object. While the pointer or crosshair rests on an object, a small panel fixed in one place on screen shows just those fields, for fast interaction. Pins are saved with the player's settings.
- **Generic by construction.** Property fields come from reflection and the same metadata hook the editor uses (names, units, descriptions). Each kind of state supplies its fields the same way, so a new module needs no inspector code.
- **On the wire.** State the client already has is shown directly; detail it doesn't, such as a far machine's internals, is requested from the authority while the window is open, as container contents are today.

## Window modes

Windows get a border, and informational windows can be turned into HUD. Not built: the floating windows lack what the modes need (see Prerequisites).

- **Border.** A normal window has a border around its frame, so it stands apart from what is behind it.
- **Three modes**, for informational windows such as the inspector, the pinned fields panel, vessel status and the profiler; windows for editing, like Settings and the Game Data Editor, stay normal.
  - **Normal:** border, title bar with its buttons, background and resize grip, as today.
  - **Borderless:** no border, title bar or background; only the content shows, over the world. It can still be moved and stays clickable.
  - **Pinned:** borderless and locked in place. It becomes HUD: the pointer passes through it to whatever is behind, it never takes hover, clicks, the wheel or keys, and gameplay input works over it. Ctrl+Shift+left click on it unlocks it, back to borderless; that is a rebindable action, as every key is (docs/input.md).
- **Stacking.** Normal and borderless windows stack as windows do now, raised by opening and pressing. Pinned windows draw with the HUD, behind every window, and are never raised.
- **Saved.** Each window's mode, place and size are saved with the player's settings, per kind of window, so a HUD made of pinned windows comes back next time.
- **Prerequisites.**
  - Nodes that hit testing skips (pointer-events none in CSS terms); `ui/dom_hit_test.hpp` has no such opt-out yet.
  - Moving a window without its title bar.
  - The unlock action matched against the rectangles of pinned windows, since hit testing no longer reaches them.
  - A saved layout per kind of window, which windows don't keep yet beyond the session.
  - Text that stays readable over the world without a background, such as an outline or shadow.
- **Open questions.**
  - How a borderless window returns to normal without its title bar: the unlock chord again, a control shown while hovering it, or a key.
  - Whether a pinned window can be partly transparent rather than fully, and whether its opacity is a setting.
  - Whether pinned windows hide while menus or editing windows are open.

## Factions

The game is mostly cooperative against the environment and NPC factions, with player against player allowed.

- **A faction** owns vessels, buildings, furniture and items. Players belong to one faction; a faction can have several players. NPC factions are generated at random from the world seed, as terrain and deposits are; player factions are world state.
- **Player characters** are the characters a player plays as, directly, in first person or by piloting. Each belongs to one player, and a player may have several. Only that player controls them.
- **Player faction characters** belong to the faction but to no player. Players of the faction command them through gameplay colony jobs, including telling them to sleep, but never play as them.
- **Relations** between factions are allied, neutral or hostile. PVP is two player factions being hostile; a world option allows it or not.
- **Ownership moves from players to factions.** Today vessels and characters belong to a player; they will belong to a faction, and characters may additionally belong to a player.

**Identity**

- **Key pairs.** A client generates an Ed25519 key pair once, or uses an existing one, and keeps it in its config; it uses the same key on every server. Joining, it proves the key by signing a challenge from the server, so the private key never leaves the client. Today's per-server shared secret goes away.
- **Profiles.** The client also names a profile, a string. The public key and the profile name together are a player profile in a server's saved world, so one key can hold several profiles on one server.
- **Later**, the key may be issued by Steam instead of generated.
- **Library (proposal, to confirm at R4):** Monocypher, one portable C file with Ed25519, rather than the much larger libsodium. The transport stays unencrypted for now, which suits trusted playtest networks.

## Damage

Two kinds: part damage and module damage. A part contains its modules.

- **Part damage** is structural: impacts, explosions, extreme heat. It weakens and then breaches the part, letting contents leak, and finally disintegrates it, removing it from the structure. Parts welded only through it come loose as a new vessel. Storage furniture loses integrity at a capped rate ([furniture.md](furniture.md#damage-planned-with-the-damage-system)).
- **Module damage** is functional: overheating, overspeed, overload, running outside a rated band, wear. It lowers a module's performance and then stops it, without harming the part around it, and is repaired in place. A part whose structure is badly damaged also stops its modules.
- **Pipes, cables and shafts** take part damage: they have no modules. A pipe bursts past its pressure rating and a shaft snaps past its torque rating; once broken, the connection is removed, splitting its network.
- **Character health** is separate and belongs with factions and combat.
