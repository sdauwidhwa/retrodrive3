# Crafting

Status: recipes, crafting environments, the craft command and the recipe list in the inventory window are built ([Order of work](#order-of-work), steps 1 and 2); part environments are next.

Crafting turns items into other items and parts. Construction uses the same recipes to build parts in place ([construction.md](construction.md)).

## Recipes

A recipe is a record in a recipe catalog of the data patches ([game_data.md](game_data.md)).

- **Inputs and outputs** are lists of item stacks or part kinds. A recipe can have several outputs, such as an ingot and slag.
- **One item can have several recipes,** such as planks sawn by hand or at a sawbench.
- **A primary output.** Building in place runs only recipes that have exactly one primary output, the part being built; other outputs go to the material sources.
- **An environment** says where the recipe can run (see below).
- **Inputs come from the material sources:** the acting character's inventories and gameplay containers within its reach. Outputs go to the same places.
- **Instant for now.** Crafting time comes with the character action state machine (roadmap R13), as for construction ([construction.md](construction.md#timing)).

## Built

- **Catalogs.** `recipes.json` and `crafting_environments.json` in each data patch, edited in the Game Data Editor like the others.
- **A crafting environment** is a record with a name and `wz_always_available`. By hand has it set; others come from a `crafting_environment` module naming the record, on an item the character holds anywhere in its inventories (the tool kit gives Building tools) or on a part within the character's inventory reach. A data patch adds a station with data alone.
- **A recipe** names one environment, its inputs and its outputs. Each stack names exactly one of an item or a part, with a count; a part is the fully assembled part, held as an item ([construction.md](construction.md#assembled-parts)). Container items and parametric parts cannot be inputs or outputs yet.
- **`craft_recipe_command`** runs a recipe once for a character of the player. The authority checks the environment, takes the inputs from the character's inventories (depth first, into container items) and then from parts with storage within reach, by vessel and part, and puts each output in the first of those places that admits it. All or nothing: `no_crafting_environment`, `missing_materials` or `container_full` change nothing.
- **In the inventory window**, the Crafting row below the containers lists every recipe with its environment, inputs and outputs, and what the character lacks: the environment, or materials in its inventories and storage within reach. Craft is enabled when nothing is lacking; room for the outputs is left to the authority, whose refusal shows in the footer.
- **Vanilla:** By hand and Building tools; a tool kit from 8 white metal by hand, and a small crate (a 0.32 m part with a 25 L hold, which fits in a backpack) from 6 white metal with building tools.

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

1. **The recipe catalog**, its editor view, and a craft command checked by the authority (built).
2. **By hand and tool environments**, with a recipe list in the inventory window (built).
3. **Part environments**: the crafting table and the furnace. Then the press and the 3D printer, which wait for the machine stratum (R7 to R10).
