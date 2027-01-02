#include "gameplay/inventory.hpp"
#include "gameplay/game_content.hpp"
#include "gameplay/game_data_error.hpp"

auto compile_item_definition(const item_definition& definition) -> void {
    double capacity{};
    for (size_t i = 0; i < definition.inventories.size(); ++i) {
        if (definition.inventories[i].wz_worn)
            throw game_data_field_error(fmt::format("inventories/{}/wz_worn", i), "is a container item with a worn inventory");
        capacity += definition.inventories[i].capacity_volume;
    }
    if (!(definition.mass > 0))
        throw game_data_field_error("mass", "needs a positive mass");
    if (!(definition.volume_folded > 0))
        throw game_data_field_error("volume_folded", "needs a positive folded volume");
    if (!(definition.volume_folded <= definition.volume_full))
        throw game_data_field_error("volume_full", "needs a full volume of at least the folded volume");
    if (!(capacity <= definition.volume_full))
        throw game_data_field_error("volume_full", "needs a full volume of at least the capacity of its inventories");
    for (size_t i = 0; i < definition.inventories.size(); ++i)
        if (!(definition.inventories[i].length_limit >= 0 && std::isfinite(definition.inventories[i].length_limit)))
            throw game_data_field_error(fmt::format("inventories/{}/length_limit", i), "needs a length limit of zero or more");
    for (size_t i = 0; i < definition.modules.size(); ++i)
        if (const auto* p_extractor = std::get_if<hand_extractor_module>(&definition.modules[i]))
            compile_hand_extractor_module(*p_extractor, fmt::format("modules/{}/", i));
    const auto* p_holdable = find_module<holdable_module>(definition);
    if ((definition.category == item_category::held) != (p_holdable != nullptr))
        throw game_data_field_error("category", "is held exactly when the item has a holdable module");
    if (p_holdable && !(p_holdable->length > 0 && std::isfinite(p_holdable->length)))
        throw game_data_field_error("modules", "has a holdable module without a positive length");
}

auto compile_hand_extractor_module(const hand_extractor_module& module, std::string_view path) -> void {
    if (!(module.seconds_per_unit > 0 && std::isfinite(module.seconds_per_unit)))
        throw game_data_field_error(fmt::format("{}seconds_per_unit", path), "has a hand extractor without a positive time per unit");
    if (!(module.reach > 0 && std::isfinite(module.reach)))
        throw game_data_field_error(fmt::format("{}reach", path), "has a hand extractor without a positive reach");
}

namespace {
constexpr double k_volume_tolerance = 1e-9;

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
            if (++stacks > k_inventory_stacks_limit || !serial_valid(stack.kind) || !stack.count || stack.count > k_item_stack_limit ||
                !valid_item_material(stack.traits.material))
                return false;
            const auto& definition = item_definition_of(stack.kind);
            if (!(owner.categories & item_category_bit(definition.category)) || !wz_within_length_limit(owner, stack.kind))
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

auto item_definition_of(item_kind kind) -> const item_definition& { return game_content().items.at(kind.value); }

auto actor_definition_of(container_kind kind) -> const actor_definition& {
    const auto& content = game_content();
    switch (kind) {
    case container_kind::character_walker:
        return content.actors.at(content.character_walker.value);
    default:
        throw std::logic_error("not an actor container");
    }
}

auto character_walker_capabilities_of() -> const character_walker_capabilities& { return *actor_definition_of(container_kind::character_walker).walker; }

auto inventory_definitions_of(container_kind kind) -> std::span<const inventory_definition> {
    if (kind != container_kind::character_walker)
        return {};
    return actor_definition_of(kind).inventories;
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

auto item_composition(const item_stack& stack) -> mixture_composition {
    return stack.traits.material.composition.empty() ? composition_of(item_definition_of(stack.kind).composition) : stack.traits.material.composition;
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
    return double{item_definition_of(stack.kind).mass} * mass_factor(stack.traits.material.qualities) * stack.count + inventories_mass(stack.inventories);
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
    if (!(definition.categories & item_category_bit(item_definition_of(stack.kind).category)) || !wz_within_length_limit(definition, stack.kind))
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

auto locate_inventory(std::vector<inventory_instance>& inventories, std::span<const inventory_definition> owners, container_ref container, const inventory_address& address) -> std::optional<inventory_location> {
    if (address.container == container) {
        if (address.index >= owners.size() || address.index >= inventories.size())
            return std::nullopt;
        return inventory_location{.p_inventory = &inventories[address.index], .p_definition = &owners[address.index]};
    }
    if (address.container.kind != container_kind::item || !address.container.id)
        return std::nullopt;
    inventory_location location;
    const auto         found = find_item(inventories, owners, address.container.id, location.v_lineage);
    if (!found)
        return std::nullopt;
    auto&       owner       = *found->p_stack;
    const auto& definitions = item_definition_of(owner.kind).inventories;
    if (address.index >= definitions.size() || address.index >= owner.inventories.size())
        return std::nullopt;
    location.v_lineage.push_back(owner.id);
    location.p_inventory      = &owner.inventories[address.index];
    location.p_definition     = &definitions[address.index];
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

auto inventory_deliver(std::span<const inventory_definition> owners, std::vector<inventory_instance>& inventories, const item_stack& stack) -> bool {
    return (!wz_container(stack.kind) || stack.id) && deliver(owners, inventories, stack);
}

auto wz_within_length_limit(const inventory_definition& definition, item_kind kind) -> bool {
    const auto* p_holdable = find_module<holdable_module>(item_definition_of(kind));
    return !definition.length_limit || !p_holdable || p_holdable->length <= definition.length_limit;
}

auto quick_items(std::span<const inventory_definition> owners, const std::vector<inventory_instance>& inventories, container_ref owner) -> std::vector<quick_item> {
    std::vector<quick_item> items;
    const auto              visit = [&](this const auto& self, std::span<const inventory_definition> definitions, const std::vector<inventory_instance>& instances, container_ref container) -> void {
        for (size_t i = 0; i < definitions.size() && i < instances.size(); ++i) {
            if (!definitions[i].wz_quick)
                continue;
            for (const auto& stack : instances[i].content) {
                if (item_definition_of(stack.kind).category == item_category::held)
                    items.push_back({
                        {container, static_cast<uint8_t>(i)},
                        &stack
                    });
                if (stack.id)
                    self(item_definition_of(stack.kind).inventories, stack.inventories, {container_kind::item, stack.id});
            }
        }
    };
    visit(owners, inventories, owner);
    return items;
}

auto inventory_loose_count(const std::vector<inventory_instance>& inventories, item_kind kind) -> uint64_t {
    uint64_t total{};
    for (const auto& inventory : inventories)
        for (const auto& stack : inventory.content)
            total += (stack.kind == kind && !stack.id ? stack.count : 0) + inventory_loose_count(stack.inventories, kind);
    return total;
}

auto inventory_holds_kind(const std::vector<inventory_instance>& inventories, item_kind kind) -> bool {
    return std::ranges::any_of(inventories, [&](const inventory_instance& inventory) {
        return std::ranges::any_of(inventory.content, [&](const item_stack& stack) { return stack.kind == kind || inventory_holds_kind(stack.inventories, kind); });
    });
}

auto inventory_take_container(std::vector<inventory_instance>& inventories, item_kind kind) -> std::optional<item_stack> {
    for (auto& inventory : inventories)
        for (auto stack = inventory.content.begin(); stack != inventory.content.end(); ++stack) {
            if (stack->kind == kind && stack->id) {
                auto taken = std::move(*stack);
                inventory.content.erase(stack);
                return taken;
            }
            if (auto taken = inventory_take_container(stack->inventories, kind))
                return taken;
        }
    return std::nullopt;
}

auto inventory_take(std::vector<inventory_instance>& inventories, item_kind kind, uint32_t count, std::vector<item_stack>* p_taken) -> uint32_t {
    uint32_t taken{};
    for (auto& inventory : inventories)
        for (size_t s = 0; s < inventory.content.size() && taken < count;) {
            auto& stack = inventory.content[s];
            if (stack.kind != kind || stack.id) {
                taken += inventory_take(stack.inventories, kind, count - taken, p_taken);
                ++s;
                continue;
            }
            const auto take = std::min(count - taken, stack.count);
            if (p_taken)
                p_taken->push_back({.kind = kind, .count = take, .traits = stack.traits});
            taken       += take;
            stack.count -= take;
            if (stack.count)
                ++s;
            else
                inventory.content.erase(inventory.content.begin() + static_cast<ptrdiff_t>(s));
        }
    return taken;
}

auto inventory_take_component(std::vector<inventory_instance>& inventories, item_kind kind, mixture_component component, double mass, std::vector<item_stack>& taken) -> double {
    double got{};
    for (auto& inventory : inventories)
        for (size_t s = 0; s < inventory.content.size() && mass - got > k_component_mass_tolerance;) {
            auto& stack = inventory.content[s];
            if (stack.kind != kind || stack.id) {
                got += inventory_take_component(stack.inventories, kind, component, mass - got, taken);
                ++s;
                continue;
            }
            const auto each = item_mass(stack) / stack.count * component_share(item_composition(stack), component);
            if (!(each > 0)) {
                ++s;
                continue;
            }
            const auto take = static_cast<uint32_t>(std::min<double>(stack.count, std::ceil((mass - got - k_component_mass_tolerance) / each)));
            taken.push_back({.kind = kind, .count = take, .traits = stack.traits});
            got         += each * take;
            stack.count -= take;
            if (stack.count)
                ++s;
            else
                inventory.content.erase(inventory.content.begin() + static_cast<ptrdiff_t>(s));
        }
    return got;
}

auto inventory_component_mass(const std::vector<inventory_instance>& inventories, item_kind kind, mixture_component component) -> double {
    double mass{};
    for (const auto& inventory : inventories)
        for (const auto& stack : inventory.content)
            mass += stack.kind == kind && !stack.id ? item_mass(stack) * component_share(item_composition(stack), component) : inventory_component_mass(stack.inventories, kind, component);
    return mass;
}

auto valid_inventories(std::span<const inventory_definition> owners, const std::vector<inventory_instance>& inventories, item_id next_item, std::vector<item_id>& ids) -> bool {
    size_t stacks{};
    return valid_content(owners, inventories, next_item, ids, 0, stacks);
}
