# Inventory

Status: the first slice is implemented. Characters and parts with storage, such as the cargo crate, hold inventories, only characters move items, contents count toward body mass, and an inventory window moves stacks by drag and drop.

| File | Contents |
|---|---|
| `src/gameplay/inventory.*` | Item and inventory definitions, volume and mass, admission, lookup, validation |
| `src/gameplay/inventory_simulation.cpp` | `move_item_command` and `spawn_item_command` on the authority |
| `src/target-client/ui/inventory_window.*` | The inventory window |

Inventory holds countable items: parts, tools, wearables, boxed goods. Fluids, gases and heat belong to `group_sim_circuit` (see [simulation.md](simulation.md)), never to an inventory. A tank is a circuit node, not an inventory.

## Terms

`object` is reserved, so a stored thing is an **item**.

| Name | Meaning |
|---|---|
| item | A storable thing. Data while stored, a body only when dropped (not built yet). |
| `item_kind` | Which item it is: an index into the item catalog, `data/vanilla_000/items.json` (see [game_data.md](game_data.md)). Ration pack, tool kit, flour sack, backpack, tactical vest, coal, white metal ore and shards, stone, plant fiber, wood stick, the stone and crude white metal tools, hand extractor, and each part without parameters, fully assembled ([construction.md](construction.md#assembled-parts)). |
| `item_definition` | Per-kind data: record ID, editor name, name, category, mass, folded and full volume, the inventories it has, its modules (`hand_extractor`, `crafting_environment`) |
| `item_category` | What an item counts as for admission: general, back, torso |
| `item_traits` | Per-stack data such as expiry tick and quality. Stacks merge only when their traits are equal. Not simulated yet. |
| `item_stack` | Identical items of one kind with a count. A container item is always a stack of one with an `item_id`. |
| inventory | The property of holding items. A container may have several (a vest's pockets). |
| container | Anything with at least one inventory: a character, a part with storage such as a crate, a backpack, later a machine part |
| `inventory_definition` | An inventory's props: name, volume capacity, item limit, allowed categories, worn. A character's come from `data/vanilla_000/actors.json`, along with its mass, movement and reach; a part's from its `gameplay_container` module. |
| `inventory_instance` | The data block of one inventory on one container. What other things reference: a machine's input and output, a crafting table's tool drawer and staging area. |
| `inventory_content` | The stacks inside an `inventory_instance` (its `content` member) |
| `container_ref` | A character or a container item by ID, or a vessel part by vessel and part ID |
| `inventory_address` | A `container_ref` plus the index of one of its inventories. Stable while the container exists. |

Future item data goes into `item_traits` (or, for container items, beside their inventories), so merging, saving and the wire pick it up without new paths.

## Volume and capacity

- A container item's total capacity never exceeds its own volume: `Σ capacity_volume ≤ volume_full`. Definitions are checked when game data loads.
- Flexible items, such as backpacks and vests, are either empty and folded (`volume_folded`) or holding something and fully inflated (`volume_full`). Rigid items have equal volumes.
- An empty flexible item lying in a volume-limited inventory is packed: it cannot be filled until it is taken out (status `container_packed`). Filling therefore never changes the volume a parent sees, and no check runs up the chain. Emptying one only frees space.
- Worn inventories (`wz_worn`) on characters hang outside the body: no volume limit, only an item limit and categories.
- Mass sums recursively. An actor's body mass is its own plus everything inside it; Jolt mass and inertia scale together on every change. The EVA backpack is a 400 N force, so a loaded character accelerates less. The centre of mass stays at the shape centre.

## Nesting

- Container items can be stored: a backpack in a crate, a vest in a backpack.
- An item cannot enter itself or any inventory nested inside it (`item_refused`).
- Things made of several items or bodies, such as vessels or assemblies, are not storable.
- Saved and received inventories are bounded: depth 8, 4096 stacks per actor, 1,000,000 per stack.

## Where inventories live

| Container | Inventories |
|---|---|
| `character_walker` | Back (worn, 1 back item), Torso (worn, 1 torso item), Pockets (3 L, general) |
| Backpack | Main, 35 L of its 40 L |
| Tactical vest | Four 1 L pockets, general only |
| Part with a `gameplay_container` module | Its module's inventories, such as the cargo crate's 450 L Hold inside its 512 L; later cargo bays, machine input and output, a crafting table's drawer and staging area |

Vessels have no shared pool. Storage belongs to parts and is kept beside the vessel's layout, so moving an item never changes the layout. What a part stores counts toward the mass of the body holding it, and removing a part is refused while it holds anything (`storage_not_empty`). Storage belongs to parts, and moving items between parts is logistics (phase 5 in [simulation.md](simulation.md)). A worn vest sits in the character's Torso inventory; its pockets are reached through it and its mass counts toward the character.

## Moving items

Only characters move items. `move_item_command` names the acting character, the source address, stack index, kind and count, and the destination address. The authority checks, in order:

- the character exists and belongs to the player;
- both addresses resolve, each in the acting character, or in a vessel part with storage whose centre is within 3 m of the character's;
- the stack still has that kind and at least that count (`stale_inventory`);
- the item is not moved into itself;
- after taking it out: the destination is not packed, admits the category, item limit and volume.

The change is made on copies of the actors' inventories and committed whole: revisions increment, masses update. Plain stacks merge into the first equal stack, otherwise they are appended. Contents and revisions are part of `hash_state`.

`spawn_item_command` is a spectator tool: it creates items in any inventory, under the same admission rules. Despawning a character or a vessel destroys its contents.

## Saves and the wire

- Saved characters carry their inventories; the checkpoint holds `next_item`. Restore validates shapes, identities, categories, limits and capacities, and rejects duplicate item IDs. Older saves without inventories load as empty.
- Snapshots carry each actor's inventory revision. The server sends `container_contents` reliably when a revision changes, before the snapshot naming it, like vessel layouts. Clients validate it and attach the contents to the snapshot's states.
- Saved vessels carry the inventories of their parts that hold anything. A vessel's storage has one revision for all its parts, zero until something is first stored; when it changes the server sends `vessel_contents` with every part that holds anything, and the client checks it against the vessel's layout.

## Interaction and window

- The inventory window opens from the character (keys in [key_bindings.md](key_bindings.md#character)), either on the character or on the part with storage under the view ray within reach, loose or fixed.
- The left side lists the character and the parts with storage in reach. A container with one inventory is one row; with several, a header and a row per inventory. Container items appear under the inventory holding them.
- The right side shows the selected inventory: its path, a capacity bar in litres (or the worn limit), and rows with quantity, volume and mass. Clicking a container row opens it.
- Drag a stack onto any inventory row, onto a container row with one inventory, or onto the right side. Holding `inventory.split` (Shift) moves half, rounded up. The footer shows the character's mass and the last refusal.
- The Crafting row, below the containers, shows the recipes instead of an inventory ([crafting.md](crafting.md#built)).
- Ores from deposits arrive in the character's inventories, or a part with storage within storage reach of a core drill; see [natural_resources.md](natural_resources.md).

## Requirements not built yet

- **Lifting and assembly.** Moving an item from one inventory to another needs one or more lifters: a human, a mecha, a mechanical arm or a crane. Installing a part needs lifting and assembly; lifting is skipped when the part already sits close to its position. Both become gameplay colony jobs with preview, reservation and late fulfillment; see [gameplay_colony_jobs.md](gameplay_colony_jobs.md). Today every character lifts anything within reach, instantly.
- **Carrying with both hands.** A character can carry an item too big for its backpack, such as a sack of flour, in both hands. While carrying, the hands are busy and the item is not in any inventory volume; it counts toward mass. Dropping it makes it a loose body.
- **Character action state machine.** Carrying, picking up, dropping and using items become states of the character, with timings ([character_action_state_machine.md](character_action_state_machine.md), step 2).
- **An editor UI** for that state machine and for item definitions.
- **A player-facing wiki UI** that explains items, containers and actions.
- Loose items: a dropped item becomes an actor of its own, carried as vessels are; picking it up turns it back into data. Only items that exist for crafting drop this way: anything with interactions is a part, loose as a one-part vessel. The crate is such a part; chairs and tables follow as furniture that can be fixed, loose, held or packed; see [furniture.md](furniture.md).

## Open questions

- Which item kinds beyond the starter set the first material chain and the planned wood ([crafting.md](crafting.md#first-material-chain)): ammunition?
- Bulk solids from terrain extraction: stacks of fixed units (say 1 kg), or a separate quantity type?
- Whether characters see each other's inventories (all contents are sent to every client today).
