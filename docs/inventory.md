# Inventory

Status: the first slice is implemented. Characters and parts with storage, such as the cargo crate, hold inventories, only characters move items, contents count toward body mass, and an inventory window moves stacks by drag and drop. Dropped items lie in the world and are picked up again ([Loose items](#loose-items)).

| File | Contents |
|---|---|
| `src/gameplay/inventory.*` | Item and inventory definitions, volume and mass, admission, lookup, validation |
| `src/gameplay/inventory_simulation.cpp` | `move_item_command`, `spawn_item_command` and `craft_recipe_command` on the authority |
| `src/gameplay/loose_item_simulation.cpp` | `drop_item_command` and `pick_up_command`, and loose items vessels |
| `src/target-client/ui/inventory_window.*` | The inventory window |

Inventory holds countable items: parts, tools, wearables, boxed goods. Fluids, gases and heat belong to `group_sim_circuit` (see [simulation.md](simulation.md)), never to an inventory. A tank is a circuit node, not an inventory. Small amounts are carried in container items such as bottles ([planned](#substances-in-container-items-plan)).

## Terms

`object` is reserved, so a stored thing is an **item**.

| Name | Meaning |
|---|---|
| item | A storable thing. Data while stored; dropped, it lies in a loose items vessel ([Loose items](#loose-items)). |
| `item_kind` | Which item it is: an index into the item catalog, `data/vanilla_000/items.json` (see [game_data.md](game_data.md)). Ration pack, tool kit, flour sack, backpack, tactical vest, body harness, belt, belt holster, pouch, coal, white metal ore and shards, stone, plant fiber, wood stick, the stone and crude white metal tools and axes, hand extractor, and each part without parameters, fully assembled ([construction.md](construction.md#assembled-parts)). |
| `item_definition` | Per-kind data: record ID, editor name, name, category, mass, folded and full volume, the inventories it has, its modules (`hand_extractor`, `crafting_environment`, `holdable`, `chopping`) |
| `item_category` | What an item counts as for admission: general, back, torso, waist, attachment (a holster or pouch on a mount), bulky (carried in both hands) or held (taken in hand; exactly the items with a `holdable` module) |
| `item_traits` | Per-stack data: what the items are made of and their qualities ([mixtures.md](mixtures.md#tags-facts-and-effects)), and an expiry tick, not simulated yet. Stacks merge only when their traits are equal. |
| `item_stack` | Identical items of one kind with a count. A container item is always a stack of one with an `item_id`. |
| inventory | The property of holding items. A container may have several (a vest's pockets). |
| container | Anything with at least one inventory: a character, a part with storage such as a crate, a backpack, later a machine part |
| `inventory_definition` | An inventory's props: name, volume capacity, item limit, allowed categories, worn, the longest held item it admits (`length_limit`, zero for any) and quick ([Holding](#holding)). A character's come from `data/vanilla_000/actors.json`, along with its mass, movement and reach; a part's from its `gameplay_container` module. |
| `inventory_instance` | The data block of one inventory on one container. What other things reference: a machine's input and output, a crafting table's tool drawer and [staging inventory](crafting.md#staging-inventory). |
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
| `character_walker` | Back (worn, 1 back item), Torso (worn, 1 torso item), Waist (worn, 1 belt), Pockets (3 L, general and held items up to 0.35 m), Carried (worn, 1 bulky item); all quick but Carried |
| Backpack | Main, 35 L of anything but bulky items; Holster, quick, 1 held item up to 2 m; 48 L in all |
| Back sling (back) | Holster, quick, 1 held item up to 2 m |
| Tactical vest | Four mounts, quick, 1 attachment each |
| Body harness (torso, spawned only) | Two holsters, quick, 1 held item up to 2 m each; two mounts |
| Belt (waist) | Three mounts |
| Belt holster (attachment) | Holster, quick, 1 held item up to 1 m |
| Pouch (attachment) | 1 L, quick, general items |
| Basket (a part, stored as a bulky item) | 15 L of general and held items up to 0.8 m |
| Part with a `gameplay_container` module | Its module's inventories, such as the cargo crate's 450 L Hold inside its 512 L; later cargo bays, machine input and output, a crafting table's drawer and staging area |

Vessels have no shared pool. Storage belongs to parts and is kept beside the vessel's layout, so moving an item never changes the layout. What a part stores counts toward the mass of the body holding it, and removing a part is refused while it holds anything (`storage_not_empty`). Storage belongs to parts, and moving items between parts is logistics (phase 5 in [simulation.md](simulation.md)). A worn vest sits in the character's Torso inventory; its mounts are reached through it and its mass counts toward the character. Parts with storage admit every category.

## Moving items

Only characters move items. `move_item_command` names the acting character, the source address, stack index, kind and count, and the destination address. The authority checks, in order:

- the character exists and belongs to the player;
- both addresses resolve, each in the acting character, or in a vessel part with storage whose centre is within 3 m of the character's;
- the stack still has that kind and at least that count (`stale_inventory`);
- the item is not moved into itself;
- after taking it out: the destination is not packed, admits the category, item limit and volume.

The change is made on copies of the actors' inventories and committed whole: revisions increment, masses update. Plain stacks merge into the first equal stack, otherwise they are appended. Contents and revisions are part of `hash_state`.

`spawn_item_command` is a debug free camera tool: it creates items in any inventory, under the same admission rules. Despawning a character or a vessel destroys its contents.

## Holding

A character has a main hand and an off hand. Neither is an inventory: a hand names a held item in a **quick** inventory (`held_main_hand`, `held_off_hand` on the character: the inventory's address and the item kind), and the item stays there. An inventory is quick when every inventory from the character down to it is quick, so the pockets, a holster on the backpack and a pouch on a belt are, while a pouch packed in the backpack's Main is not.

- **Quick items** are the held items in quick inventories, depth first. Their numbers show in the inventory window and in the quick bar; `walker.hold_1` to `9` (1 to 9) take one in the main hand and Shift with the number in the off hand, and the same key again lets go. The window and the status line show what each hand holds.
- **Quick bar.** At the bottom of the screen, while the camera is on the focused character, a slot per quick item, up to nine: its number, its category's colour, its name and count, and the hand holding it, on a lighter background while held. The key hints move above it when they would overlap.
- **Grips** (`holdable` module, beside a length in metres): one hand, either hand; two hands, held in the main hand, leaving the off hand empty; main hand only (firearms, so reloading and ejected casings stay away from the camera); off hand only (shields). Taking something in one hand lets go of a two-handed item; a hand can hold the other hand's stack only if it has two items.
- **Holsters** are inventories that hold exactly one held item up to a length: a belt holster 1 m, which takes a sword, a pickaxe or an axe but not a spear or a long gun; the back sling's, the backpack's and the body harness's 2 m, which take shovels and spears.
- **Mounts** take one attachment each, a belt holster or a pouch, so every holster on a belt or vest is a pouch given up: weapons and tools share the holsters, consumables and ammunition the pouches.
- **Bulky items** such as the basket go only in Carried. The basket is a part whose item is bulky, so dropped it stands on its own as a loose part, holding what it held, and picking it up puts it back in Carried. While the character carries one, both hands are busy: nothing can be held (`hands_busy`) and bare hands do not work.
- Every tick the hands let go of what is no longer a quick item, no longer fits its grip, or of everything while something bulky is carried. `hold_item_command` refuses `not_holdable`, `wrong_hand` and `hands_busy`. Held items are saved with the character, sent in snapshots and hashed.
- Using the held item: extraction works with the item in the main hand, or bare hands when the main hand is empty ([natural_resources.md](natural_resources.md#extraction)).

**Seeing it.** What is carried and held shows in first and third person. A carried part item, such as the basket, is drawn with its part's shape, with its fill step ([furniture.md](furniture.md#fill-steps)), in front of the chest, the arms reaching for it; in first person, low in front of the view. Held items are placeholder rods of their holdable length, in one colour, in the hand holding them: the right is the main hand, and a two-handed item lies between the hands. First person shows no body or arms.

### Throwing

G (`walker.throw`, in the `walker.hands` scope, which the seat blocks) sets down what is carried, as dropping it does. Held longer than 0.2 s, it throws instead, faster the longer, from 0 to full at 1.2 s; the key hint shows the share while charging. `drop_item_command` carries a `speed` along the look, from 0 up to `k_throw_speed_limit`, 6 m/s, added to the character's velocity; a faster one is refused (`invalid_payload`).

Planned for weapons: what an item does comes from its modules (melee, firearm, artifact such as a staff, book or orb, shield, tool, felling), so tools are poor melee weapons and an axe is both. Mixed pairs follow from the grips: shield and sword, shield and staff, sword and staff, two swords, sword and firearm. Two firearms are not allowed, since no reload works for them. A left-handed setting would mirror the hands.

## Saves and the wire

- Saved characters carry their inventories; the checkpoint holds `next_item`. Restore validates shapes, identities, categories, limits and capacities, and rejects duplicate item IDs. Older saves without inventories load as empty.
- Snapshots carry each actor's inventory revision. The server sends `container_contents` reliably when a revision changes, before the snapshot naming it, like vessel layouts. Clients validate it and attach the contents to the snapshot's states.
- Saved vessels carry the inventories of their parts that hold anything. A vessel's storage has one revision for all its parts, zero until something is first stored; when it changes the server sends `vessel_contents` with every part that holds anything, and the client checks it against the vessel's layout.

## Interaction and window

- The inventory window opens from the character (keys in [key_bindings.md](key_bindings.md#character)), either on the character or on the part with storage under the view ray within reach, loose or fixed.
- The left side lists the character and the parts with storage in reach, loose items among them. A container with one inventory is one row; with several, a header and a row per inventory. Container items appear under the inventory holding them. A slot for one item that holds one shares its row with it (Waist · Belt, Holster · Stone axe), and a container item's own rows take the slot's name in front.
- The right side shows the selected inventory: its path, a capacity bar in litres (or the worn limit), and rows with quantity, volume and mass. Clicking a container row opens it.
- Batches, stacks of one kind that differ in what they are made of ([mixtures.md](mixtures.md)), fold into one row with their total. Clicking it lists them below it, each with its composition and alloy, or its qualities. Dragging the folded row moves every batch, or with Shift half the total.
- Drag a stack onto any inventory row, onto a container row with one inventory, or onto the right side. Holding `inventory.split` (Shift) moves half, rounded up. Released outside every window, it is dropped ([Loose items](#loose-items)). The footer shows the character's mass, and the last refusal on its own line below it.
- The Crafting row, below the containers, shows the recipes instead of an inventory ([crafting.md](crafting.md#built)).
- What a character extracts arrives in its inventories, then in storage within its inventory reach, such as a basket set down beside it; a core drill's ore arrives in a part with storage within its storage reach; see [natural_resources.md](natural_resources.md#extraction).

## Loose items

Dropped items lie in the world as vessels, so they are carried, grouped, saved and sent as any vessel and need no paths of their own.

- **Loose items vessels.** Items lie in a one-part vessel of the Loose items part (`vanilla_000:126`, an engine reference): a cube with one 1 m³ inventory and almost no mass of its own, its edge the smallest whole centimetre whose cube holds what it holds, from 5 cm to 1 m. It is resized whenever what it holds changes, including by a core drill filling it, and removed once empty. It is not in the Build window (its category is empty), and nothing is built from it, onto it or out of it, nor is it attached (`not_buildable`).
- **Dropping.** `drop_item_command` names the character, the source stack, its kind and a count, as a move does, and is checked the same way. Released outside every window, a dragged stack is dropped. What is dropped lies ahead of the character, from its centre's height up, facing as it does, moving as it moves, and is lifted up to 2.5 m clear of whatever lies there; otherwise `occupied_space`.
- **Grouping** of plain items is a world rule, Dropped items, which can change before loading; see the table below. A container item lies whole in one loose items vessel with what it holds, under every rule.
- **Parts.** An assembled part's item ([construction.md](construction.md#assembled-parts)) lies as that part, one loose one-part vessel per item, under every rule; a part with storage is a container item and lies holding what it held.
- **Limits.** A drop needing more vessels than the world's vessel limit allows is refused (`vessel_limit`), and a stack too big for one loose items vessel cannot be dropped whole.
- **Picking up.** `pick_up_command` names the character and a loose one-part vessel within its inventory reach. From loose items it takes as much of each stack as fits into the character's inventories, its own first and then the container items it holds, splitting stacks; `container_full` if nothing fits. A part with an item form comes back as that item holding what the part held, unless someone sits on it (`seat_taken`), it belongs to another faction (`not_owner`) or it has no item form, as parts with parameters do (`not_storable`). Loose items belong to whoever dropped them but anyone may take from them, as from any storage in reach. Opening loose items like storage, with the interact key, moves stacks one by one.
- **Keys.** Pick up on the [interaction panel](key_bindings.md#interaction-panel), with loose items named by what they hold.

| Dropped items rule | A drop of plain items |
|---|---|
| Piles (default) | Joins the nearest loose items vessel within the character's inventory reach that admits it, other than the one it came from; otherwise starts one. |
| One per stack | Lies as its own loose items vessel. |
| One per item | Each item lies as its own loose items vessel, as a stress test of the vessel system. |

Under one per item, 700 stones dropped at once on the ground fall into a heap that comes to rest with none in the rock. Ticks then take about 11 ms instead of 0.05 ms on the Windows development machine and 22 ms on the Linux laptop, against 16.7 ms per tick at 60 ticks per second. On Windows that is mostly per-vessel upkeep outside the physics step: terrain colliders around each actor (about 2.7 ms), terrain gravity looked up per vessel (2 ms), air forces and carriers (about 1 ms), and the physics step itself (3.5 ms).

## Substances in container items (plan)

Decided 2027-01-01: liquids, gases and powders are carried only in container items made for them. The rest is proposed.

- **Containers.** An item with a substance container module, such as a bottle, jerrycan, gas canister or sack, has a capacity and says whether it holds liquid, gas or powder. Whole solid pieces, such as coal, ice or ingots, stay ordinary counted items.
- **Contents are a trait.** `item_traits` gains the mass of each component held, in whole grams, so equally filled bottles stack and others don't. The contents add to the item's mass; its volume stays that of the container. They are not an inventory and take no `item_id`.
- **Inert while carried.** Contents have the surroundings' temperature and do not react, boil or settle; heat is lost on filling, so steam cannot be bottled.
- **Filling and pouring** move a mixture between a container item and a tank or another container item, mixing with what is there. They are new commands, offered on the interaction panel.
- **Recipes** may take or give a substance: a component, a mass and a minimum purity. It is taken out of container items and tanks within reach, the emptied container staying where it is. An output goes only into an empty container or one holding the same component, so crafting never spoils other contents.

## Requirements not built yet

- **Lifting and assembly.** Moving an item from one inventory to another needs one or more lifters: a human, a mecha, a mechanical arm or a crane. Installing a part needs lifting and assembly; lifting is skipped when the part already sits close to its position. Both become gameplay colony jobs with preview, reservation and late fulfillment; see [gameplay_colony_jobs.md](gameplay_colony_jobs.md). Today every character lifts anything within reach, instantly.
- **Carrying with both hands.** Built for bulky items such as the basket ([Holding](#holding)); a sack of flour could become bulky too.
- **Character action state machine.** Carrying, picking up, dropping and using items become states of the character, with timings ([character_action_state_machine.md](character_action_state_machine.md), step 2).
- **An editor UI** for that state machine and for item definitions.
- **A player-facing wiki UI** that explains items, containers and actions.

## Open questions

- Which item kinds beyond the starter set the first material chain and the planned wood ([crafting.md](crafting.md#first-material-chain)): ammunition?
- Bulk solids from terrain extraction: stacks of fixed units (say 1 kg), or a separate quantity type?
- Whether characters see each other's inventories (all contents are sent to every client today).
