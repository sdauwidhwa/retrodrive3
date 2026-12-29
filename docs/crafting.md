# Crafting

Status: design only. Nothing crafts yet; items come only from deposits and the spawn item command.

Crafting turns items into other items and parts. Construction uses the same recipes to build parts in place ([construction.md](construction.md)).

## Recipes

A recipe is a record in a recipe catalog of the data patches ([game_data.md](game_data.md)).

- **Inputs and outputs** are lists of item stacks or part kinds. A recipe can have several outputs, such as an ingot and slag.
- **One item can have several recipes,** such as planks sawn by hand or at a sawbench.
- **A primary output.** Building in place runs only recipes that have exactly one primary output, the part being built; other outputs go to the material sources.
- **An environment** says where the recipe can run (see below).
- **Inputs come from the material sources:** the acting character's inventories and gameplay containers within its reach. Outputs go to the same places.
- **Instant for now.** Crafting time comes with the character action state machine (roadmap R13), as for construction ([construction.md](construction.md#timing)).

## Crafting environments

| Environment | Provided by |
|---|---|
| By hand | Always available to a character |
| By hand with building tools | A tool item in the character's inventories, found by its module, as the hand extractor is today |
| Crafting table | A part with a crafting table module within reach |
| Furnace | A part with a furnace module within reach; its recipes list a combustible, such as coal, among their inputs |
| Press machine | A part with a press module within reach; later powered by the machine stratum |
| 3D printer | A part with a 3D printer module whose printing arms point at the site; works in build mode for building in place |

Environments are modules, so a data patch adds one by adding a module to a record. A recipe names the environment it needs.

## First material chains (planned)

The raw materials come from [natural_resources.md](natural_resources.md#planned-sources).

- **Stone tools.** Loose stone gathered by hand. A stone shovel crafted by hand from stone.
- **Ores.** A stone shovel digs gravel ores: coal and white metal gravel. White metal gravel is smelted into white metal at a furnace, burning coal.
- **Wood.** Trees chopped into logs with an axe. Logs sawn into planks by hand with building tools, or at a sawbench.

## Order of work

These steps come next on the [roadmap](roadmap.md#stages), before damage.

1. **The recipe catalog**, its editor view, and a craft command checked by the authority.
2. **By hand and tool environments**, with a recipe list in the inventory window.
3. **Part environments**: the crafting table and the furnace. Then the press and the 3D printer, which wait for the machine stratum (R7 to R10).
