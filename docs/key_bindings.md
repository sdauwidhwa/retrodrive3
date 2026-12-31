# Keys

Default key bindings, by scope. The defaults are declared in `src/target-client/input/game_actions.cpp`; this file must follow it. Players rebind keys in Settings (F1), which stores overrides in `keymap.json` under the config path. The HUD lists the bindings of the active scopes at the bottom left. How bindings, scopes and conflicts work is in [input.md](input.md).

`general.up`, `general.down`, `general.left` and `general.right` (W, S, A, D) are references: free camera movement, walking and main thrust all bind to them, so rebinding one moves all of them.

## Interface

| Keys | Scope | Action |
|---|---|---|
| F1 | Application | Open Settings in the menu |
| F10 | Application | Open or close the menu in game |
| F6 | Application | Start a profiler capture |
| F7 | Application | Stop the capture, write reports, open the timeline |
| Ctrl+F8 | Application | Show or hide Profiler and Logs |
| LMB | Interface | Press buttons, drag windows and rows |
| RMB | Interface | Pin the hovered element's tooltip |
| Wheel | Interface | Scroll |
| Tab / Shift+Tab | Interface | Next / previous focusable element |
| Enter | Interface | Confirm |
| Esc | Window | In the menu, back out of a question or picker in Settings first, then close the menu in game, or the page in the main menu. Otherwise close a window: the one under the pointer, then the focused one, then the one opened last. Esc never opens the menu, so pressing it repeatedly returns to the game. |

## Text fields

While a text field has focus, typing keys go to it before any binding.

| Keys | Scope | Action |
|---|---|---|
| Left / Right | Text field | Caret left / right, repeating while held |
| Ctrl+Left / Ctrl+Right | Text field | Previous / next word |
| Home or Up / End or Down | Text field | Start / end |
| Shift | Text field | With any caret move, extend the selection |
| Ctrl+A | Text field | Select all |
| Bksp / Del | Text field | Delete back / forward, repeating while held |
| Ctrl+Bksp / Ctrl+Del | Text field | Delete a word back / forward |
| Ctrl+C or Ctrl+Ins | Text field | Copy |
| Ctrl+X or Shift+Del | Text field | Cut |
| Ctrl+V or Shift+Ins | Text field | Paste |
| Enter | Text field | Submit, such as Create in New World |

A click places the caret and a drag selects.

## Windows

| Keys | Scope | Action |
|---|---|---|
| Home | Profiler and logs, under the pointer | Fit the capture |
| C / G / Q | Profiler and logs, under the pointer | Toggle CPU / GPU / queue lanes |
| Shift | Profiler and logs, under the pointer | Wheel scrolls lanes instead of zooming |
| Shift | Inventory, under the pointer | Drop half a stack, rounded up |

Pointer use inside windows that is not rebindable: in the timeline, wheel zooms and drag pans; in the inventory, drag a stack or a container onto an inventory, or out of every window to drop it, and click a container to open it.

## Game

| Keys | Scope | Action |
|---|---|---|
| F2 | Game | Gameplay assets |
| Ctrl+F2 | Game | Factions |
| Y | Game | Chat: open the Chat window with the line being written focused. Enter in the line sends it; Enter itself is kept free for other uses in the game |
| F3 | Game | Debug overlay: player, terrain revision, profiler status |
| F4 | Game | Terrain LOD colors |
| F5 | Game | Switch the terrain mesh between cubic and smooth |
| Hold RMB, move mouse | View | Look, or orbit the helm's vessel |
| V | View | Detach or reattach the camera: on a helm, orbit its vessel; outside every vessel, fly freely ([main.md](main.md#follow-camera)) |
| B | View | Build, or stop building: walking, not seated; with the camera detached near your faction's buildings; or with the debug free camera ([main.md](main.md#building-and-piloting-a-vessel)) |
| Wheel | Vessel orbit | Orbit distance, while the camera orbits the helm's vessel |
| Ctrl+LMB | View | Inspect the part, character or monolith under the pointer, or under the crosshair while looking; over any window, the stack or object under the pointer, such as an inventory row or a row in a tooltip ([roadmap.md](roadmap.md#object-inspector)). `game.inspect` and `ui.inspect` both use `general.inspect`, so rebinding it moves both |

## Free camera

| Keys | Action |
|---|---|
| W / S, A / D | Move forward / back, strafe |
| Space / LCtrl | Rise / sink, along gravity's up where it holds the view |
| Hold Shift | Sprint |
| Wheel | Speed |

Start sprint (a toggle) has no default key.

## Spectator

| Keys | Action |
|---|---|
| LMB | Dig terrain |
| MMB | Fill terrain |
| Q / E | Roll left / right where gravity is weak; hidden where it holds the view level |

## Build

| Keys | Action |
|---|---|
| 1-9 | Select the part in that slot of the Build window (see [main.md](main.md#building-and-piloting-a-vessel)). Parts past the ninth slot are chosen by clicking. |
| Move pointer / LMB | Preview a part on the aimed vessel / weld it; aiming at no vessel, preview a new vessel's first part on the aimed terrain or ahead of the camera / place it. While looking (RMB), the crosshair aims. A character builds within 10 m of its centre |
| Hold LAlt | Center the placement on the aimed face; the Build window can keep it on |
| G | Choose the aimed free hull end, then fit the chosen straight or bent corridor from it to the end aimed at; G again cancels ([construction.md](construction.md#parametric-parts)). With fitting on in the Build window, LMB on a free end chooses it instead. |
| Hold R / F, Z / X, Q / E | Rotate the part about the vessel's pitch, yaw and roll axes; a first part turns from upright, facing away from the camera |
| 0 | Restore the original rotation |
| O | Show or hide the Build window, where every option above can also be set |
| Del | Remove the aimed part with its pipes, cables and shafts, unless that would cut the vessel in two. Removing the last part removes the vessel. |
| T | Attach the aimed loose one-part vessel, such as a crate, to the vessel of your faction it rests against, squared up against the face nearest it; or detach the aimed part of a larger vessel into a loose one-part vessel, unless that would cut the vessel in two. Either keeps what it holds. |

Pipes, cables and shafts are chosen in the Build window like parts, after them. With one chosen, its kind's free sockets show as small cubes in its colour. LMB on a socket starts a connection and LMB on a matching socket lays it; the preview is red, with the reason, when the building rules refuse it. LMB on the first socket again, or away from sockets, cancels. Del removes the aimed connection of that kind.

## Character

| Keys | Action |
|---|---|
| W / S, A / D | Walk when grounded, thrust along the look with the EVA backpack when floating |
| Space / LCtrl | Jump when grounded (LCtrl is kept for stealth, not built yet); when floating, thrust up / down along the look |
| Q / E | Roll left / right where gravity is weak; hidden where it holds the view level |
| I | Open or close the inventory |
| Wheel | Pick a row of the [interaction panel](#interaction-panel) |
| F | Do the picked interaction |
| G | Set down what is carried, such as a basket; held longer, throw it, faster the longer ([inventory.md](inventory.md#throwing)). Off while seated |
| 1 to 9 | Take that quick item in the main hand, or let go of it ([inventory.md](inventory.md#holding)); the inventory window shows the numbers |
| Shift+1 to Shift+9 | The same in the off hand |

### Interaction panel

Beside the view's centre, without a background, the panel lists what the focused character can do around it, one row per object: its name on the left and its interactions stacked on the right, so a name wrapping onto two lines does not spread them apart. Objects run nearest first; rows that cannot be done now, with the reason, are dimmed. Nothing needs aiming: the object aimed at is picked first, its first row, else the nearest object's; the wheel then picks the row above or below, until the aim moves to another object. The picked row and its object are drawn in a stronger orange. F does the picked row. The panel hides when nothing is in reach, and its keys with it.

The panel saves steps around tools:

- **Taking the tool.** A row that needs another tool in the main hand takes the first quick item that works first, and says so (Fell, taking the Stone axe). One that needs bare hands lets go of what the main hand holds (Snap off sticks and fiber, letting go of the Stone axe). Only rows with no such quick item stay dimmed.
- **What is in hand first.** On a standing tree, Fell comes before Snap off while an axe is in the main hand, after it otherwise.
- **Progress.** Stop gathering shows how far the unit or stroke under way is (Stop gathering, 40%); on a felled tree's part, Stop cutting shows how much of it is cut, and on a part being repaired, Stop repairing how much damage is left.

An idea not built: a key on each row, such as F, R and V for the first three, so a row needs no wheel.

| Interaction | Where |
|---|---|
| Take the (seat) | A seat's handle within 1.8 m; the nearest free seat of the part |
| Get off | The seat the character is on |
| Open | A part with storage within 3 m, such as a crate or loose items: opens the inventory window on it |
| Pick up | A loose object within 3 m: as much of loose items as fits, or a loose part with an item form, such as a small crate, as that item ([inventory.md](inventory.md#loose-items)) |
| Gather | A finite deposit within reach of the tool in the main hand or of bare hands, or a tree trunk with bare hands, which snap off sticks and fiber ([natural_resources.md](natural_resources.md#extraction)) |
| Fell | A standing tree within an axe's reach, with the axe in the main hand; a felled tree's root, with how much is cut ([natural_resources.md](natural_resources.md#felling-and-cutting-up)) |
| Cut up | A felled tree's trunk or crown within an axe's reach, with how much is cut; a standing tree's trunk says Fell it first |
| Stop gathering | In place of Gather on what the character gathers from, with the progress |

Gathering is a state, like a seat: the character keeps at it until stopped by Stop gathering, a walking or thrust key, or taking a seat, or until nothing more comes of it: the source is empty or out of reach, the hand no longer works on it, or there is no room for the next unit. The status line says Gathering while it lasts.

## Seat

While the focused character is seated, the seat scope takes over the walking keys and blocks the build and spectator tools. The key hints show only the slots the seat kind names, labelled with its names ([flight.md](flight.md#seats)); I, F with the interaction panel and the look keys still work.

| Keys | Action |
|---|---|
| D / A | Seat axis 1 (the Hinge lever's Turn; the Helm's Yaw; the Hand crank's Crank) |
| W / S | Seat axis 2 (the Helm's Throttle, which stays where it is set) |
| Space / LCtrl | Seat axis 3 (the Helm's Buoyancy, which stays where it is set) |
| T / G | Seat axis 4 (the Helm's Pitch); off F, which the interaction panel takes |
| LMB, Z, X, C | Seat buttons 1 to 4 |

## Planned vessel commands

Proposed in [flight.md](flight.md); not built. In vessel focus the keys command the vessel as a whole; only operated parts follow.

| Keys | Action |
|---|---|
| W / S | Pitch nose down / up (momentary) |
| A / D | Yaw left / right (momentary) |
| Q / E | Roll left / right (momentary) |
| Z / X | Throttle up / down (maintained) |
| To be chosen | Buoyancy up / down (maintained, airships) |
| To be chosen | Turn the rotation keys into translation (space) |

## Changes to defaults

- The profiler timeline moved from F8 to Ctrl+F8 (F8 was then the character).
- F8 (character), F9 (create a vessel), F10 (pilot) and F11 (save) were removed: Gameplay assets (F2) offers the first three, and Save is in the menu, which F10 now opens. Keymap files naming `game.walker`, `game.create_vessel`, `game.pilot` or `game.save` are stale.
- Centering a part on a face moved from Shift to LAlt (Shift sprints the free camera).
- `build.slot_1` to `build.slot_9` (keys 1-9) replaced `build.frame` (1) and `build.engine` (2). Keymap files naming those are stale.
- One `window.close` (Esc) replaced the per-window close actions `explorer.close`, `inventory.close`, `settings.close` and `diagnostics.close`. Keymap files naming those are stale.
