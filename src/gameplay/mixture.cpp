#include "gameplay/mixture.hpp"
#include "gameplay/data_patch.hpp"
#include "gameplay/game_content.hpp"
#include "gameplay/game_data_error.hpp"

auto mixture_component_of(mixture_component component) -> const mixture_component_definition& { return game_content().mixture_components.at(component.value); }

auto composition_of(const mixture_masses& masses, uint16_t step) -> mixture_composition {
    double total{};
    for (const auto& [component, mass] : masses)
        total += mass;
    if (!(total > 0))
        return {};
    const auto          largest = std::ranges::max_element(masses, {}, [](const auto& entry) { return entry.second; })->first;
    mixture_composition out;
    int                 left = k_mixture_whole;
    for (const auto& [component, mass] : masses) {
        const auto share = static_cast<uint16_t>(std::lround(mass / total * k_mixture_whole / step) * step);
        if (component != largest && !share)
            continue;
        out.push_back({component, share});
        if (component != largest)
            left -= share;
    }
    // The largest takes what rounding left over.
    std::ranges::find(out, largest, &mixture_share::component)->share = static_cast<uint16_t>(left);
    return out;
}

auto composition_of(std::span<const mixture_entry> entries) -> mixture_composition {
    mixture_masses masses;
    for (const auto& entry : entries)
        masses[entry.component.index] += entry.share;
    return composition_of(masses, 1);
}

auto valid_composition(const mixture_composition& composition) -> bool {
    uint32_t total{};
    for (size_t i = 0; i < composition.size(); ++i) {
        if (!serial_valid(composition[i].component) || !composition[i].share || (i && !(composition[i - 1].component < composition[i].component)))
            return false;
        total += composition[i].share;
    }
    return composition.empty() || total == k_mixture_whole;
}

auto component_share(const mixture_composition& composition, mixture_component component) -> double {
    const auto found = std::ranges::find(composition, component, &mixture_share::component);
    return found != composition.end() ? static_cast<double>(found->share) / k_mixture_whole : 0;
}

auto add_masses(mixture_masses& masses, const mixture_composition& composition, double mass, bool wz_metals_only) -> void {
    for (const auto& [component, share] : composition)
        if (!wz_metals_only || mixture_component_of(component).family == mixture_family::metal)
            masses[component] += mass * share / k_mixture_whole;
}

auto composition_text(const mixture_composition& composition) -> std::string {
    auto sorted = composition;
    std::ranges::stable_sort(sorted, std::greater{}, &mixture_share::share);
    std::string out;
    for (const auto& [component, share] : sorted) {
        auto name = mixture_component_of(component).name;
        if (!name.empty())
            name.front() = static_cast<char>(std::tolower(static_cast<unsigned char>(name.front())));
        out += fmt::format("{}{:.3g}% {}", out.empty() ? "" : ", ", share * 100.0 / k_mixture_whole, name);
    }
    return out;
}

auto valid_item_material(const item_material& material) -> bool {
    const auto& [power, durability, lightness] = material.qualities;
    return valid_composition(material.composition) && power <= 100 && durability <= 100 && lightness <= 100;
}

namespace {
auto holds(const alloy_rule& rule, double share) -> bool { return share >= rule.minimum && (share < rule.maximum || rule.maximum >= 1); }
// 1 at the rule's ideal, falling to 0 at the edges of its range.
auto closeness(const alloy_rule& rule, double share) -> double {
    if (share < rule.ideal)
        return (share - rule.minimum) / (double{rule.ideal} - rule.minimum);
    if (share > rule.ideal)
        return (rule.maximum - share) / (double{rule.maximum} - rule.ideal);
    return 1;
}
}

auto check_alloy_catalog(std::span<const alloy_definition> alloys) -> void {
    const auto refuse = [](const alloy_definition& alloy, std::string path, std::string problem) {
        throw game_data_error(alloy.id, std::move(path), problem, fmt::format("alloy {} {}", alloy.id, problem));
    };
    if (alloys.empty())
        return;
    if (std::ranges::count_if(alloys, [](const auto& alloy) { return !alloy.parent; }) != 1)
        refuse(alloys.front(), "parent", "belongs to a catalog without exactly one root, an alloy without a parent");
    for (const auto& alloy : alloys) {
        if (alloy.parent ? alloy.rules.empty() : !alloy.rules.empty())
            refuse(alloy, "rules", "needs rules if and only if it has a parent");
        size_t depth{};
        for (const auto* p_up = &alloy; p_up->parent; p_up = &alloys[p_up->parent->index.value])
            if (++depth > alloys.size())
                refuse(alloy, "parent", "is its own ancestor");
        for (const float value : {alloy.properties.hardness, alloy.properties.toughness, alloy.properties.lightness})
            if (!(value >= 0 && value <= 1))
                refuse(alloy, "properties", "needs properties from 0 to 1");
        for (size_t r = 0; r < alloy.rules.size(); ++r)
            if (const auto& rule = alloy.rules[r]; !(rule.minimum >= 0 && rule.minimum <= rule.ideal && rule.ideal <= rule.maximum && rule.maximum <= 1 && rule.minimum < rule.maximum))
                refuse(alloy, fmt::format("rules/{}", r), "needs a range from 0 to 1 around its ideal");
    }
    // Between data patches the later loaded wins; within one, metal must not fit two siblings.
    for (size_t i = 0; i < alloys.size(); ++i)
        for (size_t j = 0; j < i; ++j) {
            const auto &a = alloys[i], &b = alloys[j];
            if (!a.parent || !b.parent || a.parent->index != b.parent->index || data_patch_owner(a.id) != data_patch_owner(b.id))
                continue;
            const bool wz_apart = std::ranges::any_of(a.rules, [&](const alloy_rule& mine) {
                return std::ranges::any_of(b.rules, [&](const alloy_rule& other) { return mine.component.index == other.component.index && (mine.maximum <= other.minimum || other.maximum <= mine.minimum); });
            });
            if (!wz_apart)
                refuse(a, "rules", fmt::format("overlaps its sibling {}: some metal would fit both", b.id));
        }
}

auto alloy_of(const mixture_composition& composition) -> std::optional<alloy_result> {
    const auto&    alloys = game_content().alloys;
    mixture_masses metals;
    double         total{};
    add_masses(metals, composition, 1, true);
    for (const auto& [component, mass] : metals)
        total += mass;
    if (!(total > 0) || alloys.empty())
        return std::nullopt;
    const auto share = [&](const alloy_rule& rule) {
        const auto found = metals.find(rule.component.index);
        return found != metals.end() ? found->second / total : 0.0;
    };
    const auto   root = std::ranges::find_if(alloys, [](const auto& alloy) { return !alloy.parent; });
    alloy_result out{{static_cast<uint16_t>(root - alloys.begin())}, root->properties};
    for (bool wz_deeper = true; wz_deeper;) {
        wz_deeper = false;
        for (size_t i = alloys.size(); i-- > 0;) {
            const auto& child = alloys[i];
            if (!child.parent || child.parent->index != out.alloy || !std::ranges::all_of(child.rules, [&](const alloy_rule& rule) { return holds(rule, share(rule)); }))
                continue;
            double close = 1;
            for (const auto& rule : child.rules)
                close = std::min(close, closeness(rule, share(rule)));
            const auto toward = [&](float parent, float own) { return static_cast<float>(parent + (own - parent) * close); };
            out               = {
                {static_cast<uint16_t>(i)},
                {toward(out.properties.hardness, child.properties.hardness), toward(out.properties.toughness, child.properties.toughness), toward(out.properties.lightness, child.properties.lightness)}
            };
            wz_deeper = true;
            break;
        }
    }
    return out;
}

auto alloy_name(alloy_kind alloy) -> std::string_view { return game_content().alloys.at(alloy.value).name; }

auto qualities_for(const alloy_properties& properties, material_use use) -> item_qualities {
    const auto hundredths = [](float value) { return static_cast<uint8_t>(std::lround(std::clamp(value, 0.0f, 1.0f) * 100)); };
    switch (use) {
    case material_use::blade:
        return {hundredths(properties.hardness), hundredths(properties.toughness), hundredths(properties.lightness)};
    case material_use::machine:
        return {hundredths(properties.toughness), hundredths(properties.hardness), hundredths(properties.lightness)};
    default:
        return {};
    }
}
