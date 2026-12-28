# Character action state machine

Status: step 1 is built ([Order of work](#order-of-work)); the rest is design. Roadmap stage R13, its core built ahead of order. Code: `gameplay/character_action_state.*`; data: `character_action_states.json`.

What a character is doing, such as walking, floating, operating a seat, extracting, and later carrying, aiming, firing, reloading and being knocked down, is a set of states in one tree. Combat content needs many such states, with interruptions from almost anywhere, so transitions are not declared edge by edge.

## The tree

- **States form a tree** under one root per kind of character, named by `action_state_root` in the actor record's walker block.
- **Exclusive and parallel.** A state is exclusive by default: at most one of its children is active. A parallel state has every child active at once; its children are regions, such as arms and legs, which change independently.
- **Active states.** The root is always active. An active exclusive state has the child chosen below; an active parallel state has all its children.

```
character
├─ free                 parallel
│  ├─ arms
│  │  ├─ idle
│  │  └─ extracting
│  └─ legs
│     ├─ walking        grounded
│     └─ floating       not grounded
└─ seated              whole body, priority 1
```

## Implicit transitions

No transition is declared. Each state has conditions, which must all hold while it is active, and a priority.

- **Choosing a child.** Every tick, from the root down, each active exclusive state keeps its active child while the child's conditions hold, unless a sibling whose conditions hold has a strictly higher priority, which replaces it. With no active child, it takes the sibling of highest priority whose conditions hold, the first in catalog order on a tie; when none holds, it has no active child.
- **Leaving.** A state that stops being active takes its whole subtree with it. Entering a state enters its children the same way.
- **Interrupts.** A knockdown is a child of the root with a high priority and a condition such as a heavy hit this tick. It replaces whatever the root had, from any state below, with no edge declared.

## Whole-body actions

Actions taking both hands and feet, such as climbing a ladder, vaulting, operating a seat or lying knocked down, are siblings of the parallel state holding the regions, as `seated` is beside `free`. Entering one leaves the parallel state, so every region stops; leaving it enters the parallel state again, and each region chooses its child afresh from its conditions, so no history is stored. The same pattern repeats at any depth: under arms, two-handed carrying is a sibling of a parallel state holding the left and right hands.

## Conditions and behaviours

States are game data, edited in the Game Data Editor and added by data patches. What a condition tests and what a state does come from fixed lists implemented in the engine; WebAssembly scripts may extend them later ([game_data.md](game_data.md#scripting-with-webassembly)).

| Condition | Holds while |
|---|---|
| `grounded` | The character stands on something, or with `wz_grounded` false, does not |
| `seated` | The character holds a seat ([flight.md](flight.md#seats)) |
| `extraction_requested` | Its player is holding extraction on a deposit |

| Behaviour | What the engine does while a state with it is active |
|---|---|
| `walk` | Walking and jumping relative to the ground, while grounded |
| `backpack` | EVA backpack thrust along the look |
| `operate_seat` | The seat is manned and carries the character; movement input turns a hinge seat's hinge instead of moving the character |
| `extract` | Hand extraction from the requested deposit |

Children of a parallel state take no conditions; validation refuses them, as it refuses parents that loop.

## Determinism and the wire

- The machine runs on the authority each tick, after the walker's ground test and before its movement. Systems that run earlier in a tick, such as extraction, act on the states of the previous tick.
- The active states and the tick each was entered are part of the character's state: hashed, saved, and sent in its snapshot.
- F3 shows the focused character's active states without an active child.
- Clients pose bones from those states and their ticks, never from blended animation, so hit volumes attached to bones agree with the server ([art_assets.md](art_assets.md#animation-and-collision)).

## Order of work

1. **Core and today's actions.** The catalog, the tree with exclusive and parallel states, the choosing rule, and the conditions and behaviours above; walking, EVA, seats and extraction run on it. Item moves stay instant.
2. **Timing.** States with durations and phases, such as windup, active and recovery, for actions that take time; carrying, picking up and dropping items ([inventory.md](inventory.md#requirements-not-built-yet)).
3. **Combat.** Character health, hits, knockdown and the moves combat content needs, with damage (roadmap R6) and combat (R17).

## Open questions

- How a request from a gameplay colony job or a combat input is held until a state can take it: input buffering and how long a request lives.
- Whether a state needs a minimum time before a sibling of equal priority may take its place.
