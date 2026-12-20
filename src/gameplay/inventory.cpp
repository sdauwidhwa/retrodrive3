#include "gameplay/inventory.hpp"

namespace {
constexpr double k_volume_tolerance = 1e-9;

auto definitions() -> const std::array<item_definition, static_cast<size_t>(item_kind::count)>& {
    static const auto table = [] {
        using enum item_category;
        const auto                                                         pocket = [](std::string_view name) { return inventory_definition{.name = name, .capacity_volume = 0.001, .categories = item_category_bit(general)}; };
        std::array<item_definition, static_cast<size_t>(item_kind::count)> out{
            item_definition{.name = "Ration pack", .category = general, .mass = 0.5f, .volume_folded = 0.0008, .volume_full = 0.0008},
            item_definition{.name = "Tool kit", .category = general, .mass = 4.0f, .volume_folded = 0.006, .volume_full = 0.006},
            item_definition{.name = "Flour sack", .category = general, .mass = 25.0f, .volume_folded = 0.04, .volume_full = 0.04},
            item_definition{.name = "Backpack", .category = back, .mass = 1.2f, .volume_folded = 0.004, .volume_full = 0.04, .inventories = {{.name = "Main", .capacity_volume = 0.035}}},
            item_definition{.name = "Tactical vest", .category = torso, .mass = 1.5f, .volume_folded = 0.004, .volume_full = 0.008, .inventories = {pocket("Pocket 1"), pocket("Pocket 2"), pocket("Pocket 3"), pocket("Pocket 4")}},
            item_definition{.name = "Coal", .category = general, .mass = 0.5f, .volume_folded = 0.0004, .volume_full = 0.0004},
            item_definition{.name = "White metal", .category = general, .mass = 0.5f, .volume_folded = 0.0001, .volume_full = 0.0001},
            item_definition{.name = "Hand extractor", .category = general, .mass = 2.0f, .volume_folded = 0.0015, .volume_full = 0.0015},
        };
        for (const auto& definition : out) {
            double capacity{};
            for (const auto& inventory : definition.inventories) {
                if (inventory.wz_worn)
                    throw std::logic_error("container items have no worn inventories");
                capacity += inventory.capacity_volume;
            }
            if (capacity > definition.volume_full || definition.volume_folded > definition.volume_full || definition.volume_folded <= 0 || definition.mass <= 0)
                throw std::logic_error(fmt::format("invalid item definition {}", definition.name));
        }
        return out;
    }();
    return table;
}

struct found_item {
    item_stack* p_stack{};
    bool        wz_counted{};
};
auto find_item(std::vector<inventory_instance>& inventories, std::span<const inventory_definition> owners, item_id id, std::vector<item_id>& lineage) -> std::optional<found_item> {
    for (size_t i = 0; i < inventories.size() && i < owners.size(); ++i)
        for (auto& stack : inventories[i].content) {
            if (!stack.id)
                continue;
            if (stack.id == id)
                return found_item{&stack, !owners[i].wz_worn};
            lineage.push_back(stack.id);
            if (auto found = find_item(stack.inventories, item_definition_of(stack.kind).inventories, id, lineage))
                return found;
            lineage.pop_back();
        }
    return std::nullopt;
}

auto valid_content(std::span<const inventory_definition> owners, const std::vector<inventory_instance>& inventories, item_id next_item, std::vector<item_id>& ids, size_t depth, size_t& stacks) -> bool {
    if (depth > k_inventory_depth_limit || inventories.size() != owners.size())
        return false;
    for (size_t i = 0; i < inventories.size(); ++i) {
        const auto& owner = owners[i];
        uint64_t    items{};
        for (const auto& stack : inventories[i].content) {
            if (++stacks > k_inventory_stacks_limit || std::to_underlying(stack.kind) >= std::to_underlying(item_kind::count) || !stack.count || stack.count > k_item_stack_limit ||
                (stack.traits.quality && !std::isfinite(*stack.traits.quality)))
                return false;
            const auto& definition = item_definition_of(stack.kind);
            if (!(owner.categories & item_category_bit(definition.category)))
                return false;
            if (wz_container(stack.kind)) {
                if (stack.count != 1 || !stack.id || stack.id >= next_item)
                    return false;
                ids.push_back(stack.id);
                if (!valid_content(definition.inventories, stack.inventories, next_item, ids, depth + 1, stacks))
                    return false;
            } else if (stack.id || !stack.inventories.empty())
                return false;
            items += stack.count;
        }
        if ((owner.item_limit && items > owner.item_limit) || (!owner.wz_worn && inventory_volume(inventories[i]) > owner.capacity_volume + k_volume_tolerance))
            return false;
    }
    return true;
}
}

auto item_definition_of(item_kind kind) -> const item_definition& {
    if (std::to_underlying(kind) >= std::to_underlying(item_kind::count))
        throw std::out_of_range("item kind");
    return definitions()[std::to_underlying(kind)];
}

auto inventory_definitions_of(container_kind kind) -> std::span<const inventory_definition> {
    using enum item_category;
    static const std::array<inventory_definition, 3> character{
        inventory_definition{.name = "Back", .item_limit = 1, .categories = item_category_bit(back), .wz_worn = true},
        inventory_definition{.name = "Torso", .item_limit = 1, .categories = item_category_bit(torso), .wz_worn = true},
        inventory_definition{.name = "Pockets", .capacity_volume = 0.003, .categories = item_category_bit(general)},
    };
    static const std::array<inventory_definition, 1> crate{
        inventory_definition{.name = "Hold", .capacity_volume = 0.45},
    };
    switch (kind) {
    case container_kind::character_walker:
        return character;
    case container_kind::cargo_crate:
        return crate;
    default:
        return {};
    }
}

auto wz_container(item_kind kind) -> bool { return !item_definition_of(kind).inventories.empty(); }
auto wz_flexible(item_kind kind) -> bool {
    const auto& definition = item_definition_of(kind);
    return definition.volume_folded < definition.volume_full;
}

auto new_item_stack(item_kind kind, uint32_t count, item_id id) -> item_stack {
    item_stack stack{.kind = kind, .count = count, .id = id};
    stack.inventories.resize(item_definition_of(kind).inventories.size());
    return stack;
}

auto wz_empty(const item_stack& stack) -> bool {
    return std::ranges::all_of(stack.inventories, [](const auto& inventory) { return inventory.content.empty(); });
}
auto item_volume(const item_stack& stack) -> double {
    const auto& definition = item_definition_of(stack.kind);
    if (wz_container(stack.kind))
        return wz_empty(stack) ? definition.volume_folded : definition.volume_full;
    return definition.volume_full * stack.count;
}
auto item_mass(const item_stack& stack) -> double {
    return double{item_definition_of(stack.kind).mass} * stack.count + inventories_mass(stack.inventories);
}
auto inventory_volume(const inventory_instance& inventory) -> double {
    double volume{};
    for (const auto& stack : inventory.content)
        volume += item_volume(stack);
    return volume;
}
auto inventory_mass(const inventory_instance& inventory) -> double {
    double mass{};
    for (const auto& stack : inventory.content)
        mass += item_mass(stack);
    return mass;
}
auto inventories_mass(std::span<const inventory_instance> inventories) -> double {
    double mass{};
    for (const auto& inventory : inventories)
        mass += inventory_mass(inventory);
    return mass;
}
auto inventory_item_count(const inventory_instance& inventory) -> uint64_t {
    uint64_t count{};
    for (const auto& stack : inventory.content)
        count += stack.count;
    return count;
}

auto inventory_admits(const inventory_definition& definition, const inventory_instance& inventory, const item_stack& stack) -> inventory_verdict {
    if (!(definition.categories & item_category_bit(item_definition_of(stack.kind).category)))
        return inventory_verdict::refused;
    if (definition.item_limit && inventory_item_count(inventory) + stack.count > definition.item_limit)
        return inventory_verdict::full;
    if (!definition.wz_worn && inventory_volume(inventory) + item_volume(stack) > definition.capacity_volume + k_volume_tolerance)
        return inventory_verdict::full;
    return inventory_verdict::admitted;
}

auto inventory_insert(inventory_instance& inventory, item_stack stack) -> void {
    if (!wz_container(stack.kind))
        for (auto& existing : inventory.content)
            if (existing.kind == stack.kind && !existing.id && existing.traits == stack.traits && uint64_t{existing.count} + stack.count <= k_item_stack_limit) {
                existing.count += stack.count;
                return;
            }
    inventory.content.push_back(std::move(stack));
}

auto locate_inventory(std::vector<inventory_instance>& inventories, container_ref actor, const inventory_address& address) -> std::optional<inventory_location> {
    if (address.container == actor) {
        const auto owners = inventory_definitions_of(actor.kind);
        if (address.index >= owners.size() || address.index >= inventories.size())
            return std::nullopt;
        return inventory_location{.p_inventory = &inventories[address.index], .p_definition = &owners[address.index]};
    }
    if (address.container.kind != container_kind::item || !address.container.id)
        return std::nullopt;
    inventory_location location;
    const auto         found = find_item(inventories, inventory_definitions_of(actor.kind), address.container.id, location.v_lineage);
    if (!found)
        return std::nullopt;
    auto&       owner  = *found->p_stack;
    const auto& owners = item_definition_of(owner.kind).inventories;
    if (address.index >= owners.size() || address.index >= owner.inventories.size())
        return std::nullopt;
    location.v_lineage.push_back(owner.id);
    location.p_inventory      = &owner.inventories[address.index];
    location.p_definition     = &owners[address.index];
    location.p_owner          = &owner;
    location.wz_owner_counted = found->wz_counted;
    return location;
}

auto wz_holds_item(const std::vector<inventory_instance>& inventories, item_id id) -> bool {
    for (const auto& inventory : inventories)
        for (const auto& stack : inventory.content)
            if (stack.id && (stack.id == id || wz_holds_item(stack.inventories, id)))
                return true;
    return false;
}

auto wz_holds_kind(const std::vector<inventory_instance>& inventories, item_kind kind) -> bool {
    for (const auto& inventory : inventories)
        for (const auto& stack : inventory.content)
            if (stack.kind == kind || wz_holds_kind(stack.inventories, kind))
                return true;
    return false;
}

namespace {
auto deliver(std::span<const inventory_definition> definitions, std::vector<inventory_instance>& inventories, const item_stack& stack) -> bool {
    for (size_t i = 0; i < inventories.size() && i < definitions.size(); ++i)
        if (inventory_admits(definitions[i], inventories[i], stack) == inventory_verdict::admitted) {
            inventory_insert(inventories[i], stack);
            return true;
        }
    for (size_t i = 0; i < inventories.size() && i < definitions.size(); ++i)
        for (auto& owner : inventories[i].content) {
            const bool wz_packed = !definitions[i].wz_worn && wz_flexible(owner.kind) && wz_empty(owner);
            if (wz_container(owner.kind) && !wz_packed && deliver(item_definition_of(owner.kind).inventories, owner.inventories, stack))
                return true;
        }
    return false;
}
}

auto inventory_deliver(container_kind kind, std::vector<inventory_instance>& inventories, const item_stack& stack) -> bool {
    return !wz_container(stack.kind) && deliver(inventory_definitions_of(kind), inventories, stack);
}

auto valid_inventories(container_kind kind, const std::vector<inventory_instance>& inventories, item_id next_item, std::vector<item_id>& ids) -> bool {
    size_t stacks{};
    return kind != container_kind::item && valid_content(inventory_definitions_of(kind), inventories, next_item, ids, 0, stacks);
}
