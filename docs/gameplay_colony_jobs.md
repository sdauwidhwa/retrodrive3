# Gameplay colony jobs

Status: design only. Today a character moves items instantly within reach (see [inventory.md](inventory.md)) and construction is free. This document describes how moving items and construction become work done by actors over time. It belongs to phase 5 in [simulation.md](simulation.md).

## Capabilities

Actors offer capabilities: a character, a mecha, a mechanical arm, a crane, later machines.

| Capability | Props |
|---|---|
| Lift | Mass (later bulk), reach |
| Assemble | Rate, which part kinds |
| Travel | How the actor moves: walking, EVA, rails, fixed in place |
| Operate | Manning a station (see [flight.md](flight.md#stations)) |

Moving an item between inventories needs one or more lifters. Installing a part needs lifting it into place and then assembling it. Lifting is skipped when the part already sits close to its assembly position.

## Preview, reserve, late fulfillment

1. **Preview.** While the player plans, the UI asks whether the providers in reach have enough capability, and shows what is missing. Read only; may go stale.
2. **Reserve.** On commit, the authority checks again and reserves the providers, and the materials, for the gameplay colony job, or refuses with the reason. Nothing else can take them in between.
3. **Late fulfillment.** The reserved providers carry the gameplay colony job out over time. If one becomes unavailable, the gameplay colony job pauses and looks for a replacement instead of failing.

Today's instant move is the degenerate gameplay colony job: one provider, already in reach, zero duration.

The object inspector issues gameplay colony jobs too: reading an object's readouts and changing its settings ([roadmap.md](roadmap.md#object-inspector)).

## Derived gameplay colony jobs

A gameplay colony job decomposes into derived gameplay colony jobs: building something means travelling to the materials, picking them up, travelling back and assembling. Choosing where to fetch from needs travel cost, so gameplay colony job planning depends on pathfinding.

## Pathfinding

The hard parts: space is partitioned, simulation groups merge and split, actors and gameplay colony jobs persist in saves, and repeated gameplay colony jobs (a crafting loop) should not pay for the same search every time.

Proposed shape:

- **Navigation follows structures, not simulation groups.** Each vessel has a navigation graph in its own axes, rebuilt only when its layout revision changes. A vessel's motion never invalidates it. Terrain gets per-area graphs that are rebuilt on terrain edits. Merging and splitting `group_sim_tick`s does not touch navigation.
- **Two levels.** The top level is a small graph of areas (vessel interiors, terrain areas, open space) joined by portals: airlocks, docking ports, hatches, EVA exits. Open space needs no graph: straight lines with obstacle avoidance.
- **Cache keyed by revisions.** A path between portals is stored with the revisions of the areas it crosses, and is reused while they match. Repeated gameplay colony jobs hit the cache.
- **Asynchronous and deterministic.** Searches run on workers. Results apply on the authority at a fixed tick delay, so thread timing never changes an outcome or a hash.
- **Estimated travel when unattended.** Actors far from players advance along path cost instead of simulating each stride, consistent with glide and warp (phase 4).

## Delivery order

1. Gameplay colony jobs within one area: one vessel interior plus crates in reach. Travel is a straight line, no pathfinding.
2. Portals between vessels and EVA, with a top-level search.
3. Terrain areas.
4. Path cache and unattended estimates.

## Open questions

- Whether materials are reserved at commit or claimed when the fetch starts.
- Priority and preemption between gameplay colony jobs that compete for providers.
- How the player sees and edits a gameplay colony job's derived gameplay colony jobs.
