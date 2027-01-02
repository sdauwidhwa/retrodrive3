#include "ui/item_material_text.hpp"
#include "gameplay/game_content.hpp"

auto metal_text(const mixture_composition& composition) -> std::string {
    const auto alloy = alloy_of(composition);
    return alloy ? std::string{alloy_name(alloy->alloy)} : std::string{};
}

auto qualities_text(const item_qualities& qualities) -> std::string {
    return fmt::format("power {} · durability {} · lightness {}", qualities.power, qualities.durability, qualities.lightness);
}

auto batch_text(const item_stack& stack) -> std::string {
    const auto& material = stack.traits.material;
    if (item_definition_of(stack.kind).use != material_use::none)
        return material.qualities == item_qualities{} ? std::string{} : qualities_text(material.qualities);
    if (material.composition.empty())
        return {};
    const bool wz_all_metal = std::ranges::all_of(material.composition, [](const mixture_share& share) { return mixture_component_of(share.component).family == mixture_family::metal; });
    return wz_all_metal ? fmt::format("{}, {}", metal_text(material.composition), composition_text(material.composition)) : composition_text(material.composition);
}

auto recipe_input_text(const recipe_stack& input, double scale) -> std::string {
    const auto need = recipe_need_of(input, scale);
    return input.contains ? fmt::format("{} with {:.3g} kg {}", recipe_stack_name(input), need.mass, mixture_component_of(input.contains->component.index).name) : fmt::format("{} × {}", need.count, recipe_stack_name(input));
}

auto recipe_input_stock_of(const recipe_stack& input, std::span<const std::vector<inventory_instance>* const> sources, double scale) -> recipe_input_stock {
    const auto kind = recipe_stack_item(input);
    const auto need = recipe_need_of(input, scale);
    const auto name = recipe_stack_name(input);
    if (input.contains) {
        const auto& component = mixture_component_of(input.contains->component.index).name;
        double      have{};
        for (const auto* p_source : sources)
            have += inventory_component_mass(*p_source, kind, input.contains->component.index);
        recipe_input_stock out{.text = fmt::format("{} with {:.2f}/{:.2f} kg {}", name, have, need.mass, component)};
        if (have + k_component_mass_tolerance < need.mass)
            out.missing = fmt::format("{} with {:.2f} kg more {}", name, need.mass - have, component);
        return out;
    }
    uint64_t have{};
    for (const auto* p_source : sources)
        have += inventory_loose_count(*p_source, kind);
    recipe_input_stock out{.text = fmt::format("{} {}/{}", name, have, need.count)};
    if (have < need.count)
        out.missing = fmt::format("{} more {}", need.count - have, name);
    return out;
}
