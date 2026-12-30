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
| Hold RMB, move mouse | View | Look, or orbit the followed vessel |
| V | View | Detach or reattach the camera |
| Wheel | View | Orbit distance |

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
| Move pointer / LMB | Preview a part on the aimed surface / weld it; when building a new vessel or building, preview the first part on the aimed terrain or ahead of the camera / place it |
| Hold LAlt | Center the placement on the aimed face; the Build window can keep it on |
| G | Choose the aimed free hull end, then fit the chosen straight or bent corridor from it to the end aimed at; G again cancels ([construction.md](construction.md#parametric-parts)). With fitting on in the Build window, LMB on a free end chooses it instead. |
| Hold R / F, Z / X, Q / E | Rotate the part about the vessel's pitch, yaw and roll axes; a first part turns from upright, facing away from the camera |
| 0 | Restore the original rotation |
| O | Show or hide the Build window, where every option above can also be set |
| Del | Remove the aimed part with its pipes, cables and shafts, unless that would cut the vessel in two. Removing the last part removes the vessel. |
| B | Attach the aimed loose one-part vessel, such as a crate, to this vessel where it stands, squared up against the face nearest it; or detach the aimed part of this vessel into a loose one-part vessel, unless that would cut the vessel in two. Either keeps what it holds. |

Pipes, cables and shafts are chosen in the Build window like parts, after them. With one chosen, its kind's free sockets show as small cubes in its colour. LMB on a socket starts a connection and LMB on a matching socket lays it; the preview is red, with the reason, when the building rules refuse it. LMB on the first socket again, or away from sockets, cancels. Del removes the aimed connection of that kind.

## Character

| Keys | Action |
|---|---|
| W / S, A / D | Walk when grounded, thrust along the look with the EVA backpack when floating |
| Space / LCtrl | Jump when grounded (LCtrl is kept for stealth, not built yet); when floating, thrust up / down along the look |
| Q / E | Roll left / right where gravity is weak; hidden where it holds the view level |
| I | Open or close the inventory |
| T | Get off the seat you are on; otherwise get on the nearest free seat of the part you aim at, or open the inventory on the part with storage you aim at, such as a crate, within 3 m |
| Hold H | Gather: extract the deposit you aim at, within the reach of the tool in your main hand or of bare hands, or snap sticks and fiber off the tree trunk you aim at with bare hands ([natural_resources.md](natural_resources.md#extraction)) |
| 1 to 9 | Take that quick item in the main hand, or let go of it ([inventory.md](inventory.md#holding)); the inventory window shows the numbers |
| Shift+1 to Shift+9 | The same in the off hand |
| P | Pick up the loose object you aim at within 3 m: as much of loose items as fits, or a loose part with an item form, such as a small crate, as that item ([inventory.md](inventory.md#loose-items)) |

## Seat

While the focused character is seated, the seat scope takes over the walking keys and blocks the build and spectator tools. The key hints show only the slots the seat kind names, labelled with its names ([flight.md](flight.md#seats)); I, T and the look keys still work.

| Keys | Action |
|---|---|
| D / A | Seat axis 1 (the Hinge lever's Turn; the Helm's Yaw) |
| W / S | Seat axis 2 (the Helm's Throttle, which stays where it is set) |
| Space / LCtrl | Seat axis 3 (the Helm's Buoyancy, which stays where it is set) |
| R / F | Seat axis 4 (the Helm's Pitch) |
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
