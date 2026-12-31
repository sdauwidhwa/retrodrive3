# Crafting

Status: recipes, crafting environments, the craft command, the recipe list in the inventory window and the first material chain with the furnace are built ([Order of work](#order-of-work), steps 1 to 3).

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
- **A recipe** names one environment, its inputs and its outputs. Each stack names exactly one of an item or a part, with a count; a part is the fully assembled part, held as an item ([construction.md](construction.md#assembled-parts)). Container items cannot be inputs or outputs yet; a parametric part can only be a single output, built in place ([construction.md](construction.md#building-from-materials)).
- **Building in place** runs recipes that make the part being placed ([construction.md](construction.md#building-from-materials)).
- **`craft_recipe_command`** runs a recipe once for a character of the player; a recipe making a parametric part is refused (`built_in_place_only`). The authority checks the environment, takes the inputs from the character's inventories (depth first, into container items) and then from parts with storage within reach, by vessel and part, and puts each output in the first of those places that admits it, a container item, such as a small crate, one at a time with a new ID. Container items cannot be inputs yet. All or nothing: `no_crafting_environment`, `missing_materials` or `container_full` change nothing.
- **In the inventory window**, the Crafting row below the containers lists every recipe in two lines. The first is its name, with what it makes when that is something else or more than one, and its environment unless every character has it. The second lists its materials with how many the character's inventories and storage within reach hold against how many it takes (Stone 2/3 · Fiber 1/1), and the environment it lacks (needs Furnace); the line is orange while anything is lacking. Craft is enabled when nothing is; room for the outputs is left to the authority, whose refusal shows under the footer.
- **Vanilla:** By hand, Building tools and Furnace; the [first material chain](#first-material-chain); a tool kit from 8 white metal shards by hand, and a small crate (a 0.32 m part with a 25 L hold, which fits in a backpack) from 6 shards with building tools.

## Crafting environments

| Environment | Provided by |
|---|---|
| By hand | Always available to a character |
| By hand with building tools | A tool item in the character's inventories, found by its module |
| Crafting table | A part with a crafting table module within reach |
| Furnace (built) | The furnace part within reach; its recipes list a combustible, such as coal, among their inputs |
| Press machine | A part with a press module within reach; later powered by the machine stratum |
| 3D printer | A part with a 3D printer module whose printing arms point at the site; works in build mode for building in place |

Environments are modules, so a data patch adds one by adding a module to a record. A recipe names the environment it needs.

## First material chain

Built. The raw materials come from [natural_resources.md](natural_resources.md#sources-of-the-first-chain).

| Step | Where | Gives |
|---|---|---|
| Pick up from the ground with bare hands | Loose stones | Stone |
| Snap off with bare hands | Standing trees | Wood stick and plant fiber in turn |
| 1 stone, 2 plant fiber, 1 wood stick | By hand | Stone shovel or stone pickaxe |
| 1 stone, 1 plant fiber, 1 wood stick | By hand | Stone spear |
| Dig with a stone shovel | White metal gravel | White metal ore |
| Dig with a stone pickaxe | Coal deposit | Coal |
| 30 stones | By hand | Furnace, a part |
| 2 white metal ore, 1 coal | Furnace | 1 white metal shards |
| 2 or 3 white metal shards, 1 plant fiber, 1 wood stick | By hand | Crude white metal spear, shovel, pickaxe or axe |
| 1 stone, 2 plant fiber, 1 wood stick | By hand | Stone axe |
| 6, 3 or 12 plant fiber | By hand | Belt, pouch or basket |
| 3 plant fiber, 1 wood stick | By hand | Belt holster |
| 4 plant fiber, 1 wood stick | By hand | Back sling, worn on the back, whose holster takes a shovel or spear |
| 1 stone, 1 plant fiber, 1 wood stick | By hand | Stone hammer, which repairs damaged parts ([roadmap.md](roadmap.md#damage)) |

Spears have no use until there is combat. Axes fell trees and cut them up into wood chunks ([natural_resources.md](natural_resources.md#felling-and-cutting-up)), which nothing uses yet. Tools work from the main hand, so a stone shovel needs a 2 m holster, on the backpack or a body harness, to be at hand ([inventory.md](inventory.md#holding)). The furnace is too big for any inventory, so it is built in place from 30 stones in build mode ([construction.md](construction.md#building-from-materials)).

- **Wood (planned).** Felled trunks, or the wood chunks cut from them, sawn into planks by hand with building tools, or at a sawbench.

## Metal shapes (plan)

Metal comes in shapes, each its own item:

| Shape | Use |
|---|---|
| shards | The crudest: irregular, blade-like bits from a primitive furnace, for crude tools |
| fittings | Parts of box-like dimensions |
| sheets, plates | Panels, hulls, armour |
| powders, pellets | Pressing, printing, alloying |
| ingots | A refined intermediate for later processes |
| sponge | Like ingots, for some metals |

- **Some metals have no crude shapes.** Advanced metals and alloys skip shards.
- **Smelting alloys ignores shape.** Any shape of the input metals goes in.
- **Crafting asks for a shape and a performance.** A recipe names the shape it needs and a performance its input must meet. Input that exceeds it lets the recipe use less material, so the part is lighter. Performance is not modelled yet; today a recipe names an item and a count.

## Order of work

These steps come next on the [roadmap](roadmap.md#stages), before damage.

1. **The recipe catalog**, its editor view, and a craft command checked by the authority (built).
2. **By hand and tool environments**, with a recipe list in the inventory window (built).
3. **Part environments**: the furnace and the first material chain (built). Then the crafting table, the press and the 3D printer, which wait for the machine stratum (R7 to R10).
