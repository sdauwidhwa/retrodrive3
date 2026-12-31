# Input, keybindings and settings

Status: phases 1 to 5 are implemented: the client runs on actions and Settings rebinds them.

| File | Contents |
|---|---|
| `src/target-client/input/keymap.*` | Declarations, bindings, compiling and conflict checks |
| `src/target-client/input/resolver.*` | Events and scopes in, the three kinds of information out |
| `src/target-client/input/game_actions.*` | The client's scopes and actions with default bindings |
| `src/target-client/input/controls.*` | Window event queue, typed text, input method, clipboard, key text and hints |
| `src/target-client/input/keymap_file.*` | The player's keymap file |
| `src/target-client/ui/settings_menu_page.*` | Settings: sections, footer and questions |
| `src/target-client/ui/control_settings_panel.*` | Its control panel, described here |
| `tests/input_test.cpp` | Tests, including the game keymap being free of conflicts |

## What the game receives

The input system turns physical input into exactly three kinds of information:

| Kind | Meaning | Example |
|---|---|---|
| `once` | An event that fired this frame, possibly several times | reload, save, start sprint |
| `continuous` | An on/off state, reported with ordered `started` and `ended` changes | hold sprint, look mode |
| `axis` | A shaped value in [-1, 1] built from continuous terms, plus a motion delta | walking, vessel pitch, camera yaw |

Gameplay and UI code read these by action. They never read raw keys. A press and release inside one frame still reports both `started` and `ended`.

## Sources and events

- **Sources** are keys, mouse buttons (`LMB`, `RMB`, `MMB`, `M4` to `M8`), wheel steps (`WhlUp`, `WhlDn`, `WhlL`, `WhlR`) and the either-side keys `Ctrl`, `Shift`, `Alt` and `Super`. `LCtrl` only matches the left key; `Ctrl` matches either.
- Key names are short (`Esc`, `PgUp`, `Num+`, `LShift`) and are both shown and stored.
- **Motion** sources (mouse x/y, wheel x/y, later gamepad axes) only feed axes.
- Input arrives as an ordered, timestamped event queue. Chords and tap/hold timing need both.
- A wheel step is a press immediately followed by a release, so it can be a terminal key but can't be held.
- **Losing window focus is an event in the queue and cancels everything.** Armed bindings end without firing, continuous states end, axes return to zero. Alt-tabbing never reloads, and a button under a held key never clicks.

## Chords

A chord is a set of **modifier keys** plus one **terminal key**, written `Ctrl+M4+W`. Any source can be a modifier key, not only Ctrl, Shift and Alt.

When a terminal key is pressed:

1. **Bucket by terminal key.** Candidates are bindings in active scopes with that terminal key whose modifier keys are all down.
2. **Maximal match.** A candidate is dropped if another candidate's modifier keys strictly contain its own. With `A+B+X` and `A+C+X` bound, pressing A, B, C then X fires both. After adding `A+B+C+X`, the same keys fire only `A+B+C+X`. A plain `X` is dropped whenever any chord on X matches, so `Ctrl+S` (save) wins over `S` (walk back).
3. **Shadowing.** Among candidates with the same modifier keys, one in a scope that is a strict ancestor of another candidate's scope is dropped. Inner scopes override outer ones. Between unrelated scopes, one under the pointer (hover chain, its ancestors, activated scopes) drops one that isn't: hovering a profiler pane and pressing Q toggles its queue lane, not the part roll.

Releasing the terminal key or any modifier key of an armed chord releases the chord.

**Held keys are never matched again.** Matching only happens on a terminal key press. Pressing or releasing a modifier key, or a scope change that activates or un-shadows a binding, starts nothing; the key has to be pressed again. Cases that want otherwise get gameplay treatment instead. Sprint is the example: walking is two axes, `start sprint` is a once action that gameplay ends when movement input drops below a threshold, and `hold sprint` is a continuous action. There is no sprint forward or sprint left.

## Actions and references

- An action is declared in code with an ID (`walker.move_forward`), a scope, a kind, a label and default bindings.
- An action with no scope is **abstract** (`general.up`): code never reads it, it exists to be referenced.
- A binding entry is either a chord or a **reference** to another action. The reference takes the plain chords of that action (every entry of a once action, the held entries of a continuous one), following references transitively. So `walker.move_forward` → `general.up` → `W`. Rebinding `general.up` moves the walker, the vessel and the menus together; overriding `walker.move_forward` alone cuts only that link. Axes can't be referenced.
- The referencing entry supplies its own role and gesture.
- References are checked when the keymap is compiled: unknown IDs and cycles are errors.

Limitations, to revisit:

- A reference can't add modifiers: there is no "Shift + `general.up`" giving `Shift+W`. The referenced chords keep their own modifiers and are taken as they are. Adding it would mean a modifier list on the reference, added to every chord it takes, and rules for a modifier the chord already has; every action would still compile to a flat list of chords.
- The target's gestures and roles are dropped, and a continuous target gives only its held chords, so a reference can't take over a toggle or latch.
- Axes can't be referenced.

## Gestures

Once actions and the forced roles of continuous actions take a gesture:

| Gesture | Fires |
|---|---|
| `press` | on press |
| `release` | on release, like a mouse click |
| `tap` | on release if held shorter than the hold time |
| `hold` | once the hold time passes |
| `repeat` | on press, then repeatedly after a delay, like menu navigation (once actions only) |

When a press fires anything, pending taps and holds of other armed bindings are cancelled.

## Continuous actions

A continuous action is one on/off state. Its entries have a role:

| Role | Gesture | Effect |
|---|---|---|
| `held` | none | On when pressed; off when the last held chord of the state is released |
| `start` | any but repeat | On |
| `end` | any but repeat | Off, even if held chords are still down |
| `toggle` | any but repeat | Flips |

- With several held bindings, the state ends only when none of them is held.
- Forced roles give latches: auto-run is `start` on a tap; releasing the last held binding or an `end` binding stops it. `start` and `end` on one chord conflict; use `toggle`.
- The state also ends when its scope becomes inactive or focus is lost.
- A continuous action can **activate a scope** while it is on. This covers stateful bindings, using the R example (not planned for this game):
  - `tap R` → `weapon.reload`
  - `hold R` → `weapon.inspect` (shows the ammo UI)
  - `R` held → `weapon.magazine_layer`, which activates the `weapon.magazine` scope
  - `1` to `0` inside `weapon.magazine` → select magazine 1 to 10, shadowing the weapon slot keys

  Selecting a magazine cancels the pending tap and hold, so it doesn't also reload. Mouse look is the same pattern: holding RMB activates a look scope whose axes read mouse motion.

The cost of a tap is that it fires on release. The settings UI should say so.

## Axes

An axis is a list of **terms**. Each term is a continuous state with its own entries and roles, and contributes its scale while on (`W` +1 and `S` -1, a toggled throttle term, references to `general.up`). The sum is clamped to [-1, 1] and shaped:

1. dead zone
2. ramp toward the target: `rise` and `fall` in units per second (0 = instant); after the input drops to zero the value `linger`s for that many seconds before falling
3. response curve: `|v|^exponent`
4. `sensitivity` and `inverted`

Motion (mouse) is reported separately as `delta`, scaled by its own scale, sensitivity and inversion but not ramped. Gamepad sticks will be a third kind of input to an axis. Shaping runs on frame time on the client, so it can't affect simulation determinism.

## Scopes

Scopes are declared in code with:

- a `parent`: a scope is active only while its parent is;
- an optional `exclusive_group`: siblings in one group are never active together (walker, build, spectator);
- a `blocks` list: while active, the listed scopes and their descendants are inactive. UI scopes never block the game; keys they don't claim keep reaching it;
- `hover_only`: the scope is active only from the hover chain, and key-only requests for it are ignored. The diagnostics panes use it.

Each frame the app requests scopes, each with an **instance** (the DOM node or entity behind it) and whether it comes from the **hover chain**. The resolver adds their ancestors and the scopes activated by continuous actions that are on, then removes blocked scopes.

- **Reach.** Keys reach every active scope. Mouse buttons, wheel steps and motion reach only the hover chain, its ancestors and activated scopes, so a click acts on what is under the cursor.
- **Leaving a scope.** When a scope stops being active, or its instance changes, its armed bindings are cancelled and its continuous states end. Holding X to dismantle item A and sliding onto item B cancels the hold; nothing is matched again.
- **Capture.** A held mouse button binding keeps its scope and instance until release unless its scope is blocked. Dragging the camera with RMB across a panel keeps looking, a drag ends on the element it started on, and the hover chain keeps following the pointer for everything else.
- **Text capture.** While a text field has focus, typing keys (no Ctrl, Alt or Super held) go to the field before any binding, and the field's `text` scope holds the editing keys. The field asks for this each update through `controls::set_text_input`, with its caret position. Characters arrive through `controls::typed`, without control characters or surrogates.
- **Input method.** The platform's own input method windows show the composition and candidates; committed text arrives through GLFW's character input on every platform. On Windows the input method is enabled only while a text field has focus, with its windows moved to the caret, and losing focus cancels a composition. Otherwise an active Chinese or Japanese input method would filter game keys, which GLFW then drops.

Input method limitations, waiting on GLFW (pinned at 3.3.9 in `cmake/dependencies.cmake`):

- GLFW 3.3 has no API to switch the input method, so only Windows limits it to text fields, through a few IMM32 calls on GLFW's window handle in `controls::apply_text_input`. On X11 GLFW focuses its input context whenever the window has focus, and on macOS every key passes through the input method. A player who leaves a CJK input method in native mode sees its composition popup while playing. The game keys still work, but whatever the input method commits is discarded.
- On X11 and macOS, keys the input method consumes still reach the bindings: the Enter that commits a composition also submits the form, and Backspace inside a composition also deletes from the field. Windows drops them (`VK_PROCESSKEY`).
- The input method windows are placed at the caret only on Windows. Wayland gets no input method at all, because GLFW 3.3 doesn't implement the text-input protocol.
- GLFW's IME pull request (glfw/glfw#2130) adds a `GLFW_IME` input mode, a caret rectangle and composition callbacks on every platform. It is still open and not in 3.5.1 (July 2026); its milestone is 3.6. LWJGL and some ports ship it as a patch. Once it is in a release, the Windows code becomes one `glfwSetInputMode(window, GLFW_IME, …)` call and a `glfwSetPreeditCursorRectangle` call shared by every platform. Check then whether it also stops consumed keys on X11 and macOS.

The client's scope tree:

```
app                      perf keys, settings
├─ ui                    press, scroll, focus next/previous, confirm
│  ├─ menu
│  ├─ hud                hover one child: one HUD window under the pointer
│  │  ├─ explorer        (a window inside the HUD tree)
│  │  └─ inventory       hover only: drag half a stack
│  ├─ window             close: every floating window's frame, in any tree
│  ├─ diagnostics        hover only: profiler and logs keys
│  ├─ settings           blocks hud and game while open
│  └─ text               a focused text field; blocks hud and game
└─ game                  assets, debug overlays
   └─ game.view          save, create, character, look, free camera, build
      ├─ view.look       activated by look: mouse motion turns or orbits the camera
      ├─ camera.free     group drive: free camera movement, sprint, speed
      ├─ mode.walker     group drive: walk, inventory, open aimed storage
      │  └─ mode.seat    seated: seat axes and buttons; blocks mode.build and mode.spectator
      │     └─ view.orbit  the camera orbits the helm's vessel: zoom
      ├─ mode.spectator  group tools: dig, fill
      └─ mode.build      group tools: parts, rotation, weld, remove, attach and detach, Build window
```

`drive` holds what WASD moves: the free camera or the character, and through a seat a part or the vessel. Detaching the camera from a character requests `camera.free` in place of `mode.walker`, and near the faction's buildings building keeps `mode.build` beside it; building while walking requests `mode.build` in place of `walker.tools`, and the debug free camera in place of `mode.spectator`. The orbit at a helm keeps `mode.walker` and `mode.seat`, so the seat keys still fly the vessel. `app`, `ui` and `hud` are declared `hover_one_child`: the pointer is over the UI or the game, over one UI tree, and over one HUD window.

Every `floating_window` frame declares the `window` scope; scopes of the window's own go on its content box. `window.close` (Esc) fires in one window instance, and each window checks whether it is its own. The instance comes from the first request naming the scope: Settings while open (it is modal), then the hovered window, then the window holding focus, then the window opened last. Instances carry a per-tree serial, so windows of the diagnostics tree and the HUD tree never collide. Below `game.view` the hover chain branches, so the free camera and the build tools both receive the pointer.

## Conflict detection

Compiling a keymap checks every pair of entries with the same chord in scopes that can be active together. Two scopes can't be active together if any of their ancestors are distinct members of one exclusive group, or if one blocks an ancestor of the other. For mouse buttons, wheel steps and motion, two unrelated scopes are also apart when their lowest common ancestor is `hover_one_child`, unless one is activated by an action: LMB on the HUD and LMB to dig never meet. For the same reason a key shared by a hover-only scope and an unrelated scope is a `shadow`: the hovered one wins (`diagnostics.queue` over `build.spin_z` on Q, `inventory.split` over `camera.sprint_hold` on Shift).

| Issue | Severity | When |
|---|---|---|
| `conflict` | error | Same chord, co-active scopes not in an ancestor relation, and gestures not a compatible pair |
| `shadow` | note | Same chord, one scope is an ancestor of the other (the inner one wins) or a hover-only scope and an unrelated one (the hovered one wins) |
| `unknown_scope`, `unknown_reference`, `reference_cycle` | error | Broken declarations or settings |
| `invalid_binding` | error | A gesture on a held binding, a role on a once action, a held wheel step, or a terminal key among the modifier keys |

The compatible pairs on one chord are any two different kinds among a `tap`, a `hold` (of once actions or forced roles) and a scope-activating held binding. Motion entries conflict the same way per motion source.

Because DOM nodes and buttons only refer to declared scopes and actions, conflicts are found when the keymap is compiled (at startup and after every settings change), not when a window opens.

## DOM routing

Every button event goes through the resolver. Only the pointer position (hover, tooltips, drag movement) and typed text bypass it.

1. **Scopes.** From last frame's layout the app builds the hover chain (the scopes from the node under the cursor up to the root, or the gameplay mode when the cursor is over the 3D view and no visible UI), then the gameplay mode, the shown tree's root scope and the focus chain.
2. **Matching** follows the rules above.
3. **Delivery.** UI code reads `ui.press` (started, active, ended) for click and drag on the hit node, `ui.scroll` for scrolling, `ui.focus_next`, `ui.focus_previous` and `ui.confirm` for focus, and `ui.pin_tooltip` to pin the hovered element's tooltip. A press also moves focus to the nearest focusable ancestor. Game code reads its actions directly. A change carries the instance of its scope, naming the element or entity it applies to.
4. **Buttons.** A node may declare a `scope` and name an `action`. It looks pressed while a binding of the action is held; a click triggers the action, reported as fired by the next update. Labels take their key text from the bindings (`Gameplay assets (F2)`).

A click outside pinned tooltips closes them (docs/main.md#tooltips; temporary, like the rest of the tooltip behaviour). Over the 3D view a backdrop takes the click, so it does nothing else; over another element the click also acts there.

## Key hints

Actions carry a label and a hint priority. The HUD lists the bound actions of the active scopes, highest priority first, with key text resolved through references. Activated scopes appear automatically. Status text such as speed or the selected part stays separate.

## Settings

The keymap file is `keymap.json` under the config path. Only overridden actions are stored, so new default bindings reach existing players. Entries are stored as text: optional role and gesture words, then a chord or `=action` (`W`, `hold R`, `start tap Ctrl+T`, `=general.up`). Unreadable entries are skipped and logged. The keymap is compiled at startup and its errors are logged.

### Settings page

F1, the menu and the HUD open it as a page of the menu (see [main.md](main.md#menu)). Its sections replace the menu's navigation, below Back, beside the selected settings panel, which lays out its own columns. Graphics comes first, a one-page panel (see [main.md](main.md#graphics-settings)). Controls is the control panel: its sections join the navigation, and it shows two columns beside it.

- **Sections** in the navigation: a folder tree. Controls holds General (the abstract actions), the scope tree and Timing. A folder's arrow collapses it.
- **Commands** of the selected section and the scopes below it, grouped by scope, each with its keys. A mark before the name gives its kind: `•` once, `~` continuous, `↔` axis; the reference picker uses the same marks. A command in an error is red; one whose draft differs from the applied keymap is accented.
- **Detail** of the selected command:
  - its scope, ID and kind, the issues it is in, and for an abstract action the commands that refer to it;
  - its bindings in sections: one for a once action; Hold to keep on, Toggle, Turn on and Turn off for a continuous one; one per term (Positive, Negative) for an axis, plus its mouse and wheel movement. The section a binding is added to gives its role;
  - for each binding a button that steps through its trigger (press, tap, hold, release, repeat; held, toggle, toggle on tap, latch on tap, release latch for axis terms) and **Remove**;
  - **Add key** captures a chord, **Add reference** picks a once or continuous command whose keys it takes (shown as `→ Up (W)`), **Add movement** adds a mouse or wheel source;
  - for an axis, steppers for dead zone, rise, fall, linger, curve, sensitivity and inversion, and a plot of output against the ramped input;
  - **Test**: the draft compiled on every change runs as a preview resolver beside the live one (`controls::set_preview`), fed the same events with only the command's scope requested. It shows the fired count, on or off, or the axis value, also marked on the plot.

Capturing (`controls::begin_capture`): buttons go to the capture instead of the bindings; the chord ends at the first release, left and right modifier keys are stored as either side, and Esc alone or a focus loss cancels. A captured wheel step becomes a toggle for continuous actions, since a wheel step can't be held.

Every panel edits its own draft. Nothing reaches the game until **Apply**, enabled when a draft differs and the keymap draft has no errors; it applies every panel: it saves `keymap.json` and swaps the live keymap, and saves `graphics_settings.json` when the graphics draft differs. The drafts survive closing the window. **Reset to default** restores one command, **Reset all** every default of the selected panel, **Revert** every panel's applied settings. These three ask first: the footer shows the question, with Cancel and the answer in Apply's place, so a double click on the asking button cannot answer it. An edit that matches the defaults removes the override.

Edits rebuild the list and detail columns. Their controls carry a `dom_node::key`, so keyboard focus moves to the rebuilt control with the same key.

The `settings` scope blocks `hud` and `game`, so keys don't drive the game while rebinding, and Esc closes Settings before any other window. Esc first backs out of an open question or picker.

Not yet built: a registry for other typed settings, and other setting sections.

## Phases

| Phase | Work | Done when |
|---|---|---|
| 1. Core | Keymap compile and checks, resolver, axis shaping | Done |
| 2. DOM | GLFW event queue, scopes on nodes, actions on buttons, pressed look; replaces `ui_action_map` | Done |
| 3. Migrate | Every raw key use becomes an action | Done: no `GLFW_KEY_` outside `input/` |
| 4. Hints and storage | Hint overlay and keymap file | Done; a general settings registry is not built |
| 5. Settings UI | Rebinding, conflict display, axis tuning | Done: rebinding `general.up` moves the free camera, walker and vessel |
| 6. Default keymap | Clean up bindings across the app, preferring chords over more keys | Partly: no conflicts reported |

Default bindings and changes to them are listed in [key_bindings.md](key_bindings.md).

Later: double tap, gamepads.
