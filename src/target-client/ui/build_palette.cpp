#include "ui/build_palette.hpp"
#include "gameplay/game_content.hpp"
#include "ui/canvas.hpp"
#include "ui/dom_widgets.hpp"

namespace {
constexpr float k_palette_width = 300;

auto definition_of(part_kind kind) -> const structure_part_definition& {
    return part_definition(kind);
}
auto definition_of(connection_kind kind) -> const connection_kind_definition& {
    return connection_kind_definition_of(kind);
}

template <class Kind, class Definition>
auto append_by_category(std::vector<build_palette_entry>& entries, const std::vector<Definition>& catalog) -> void {
    std::vector<std::string_view> categories;
    for (const auto& definition : catalog)
        if (std::ranges::find(categories, definition.category) == categories.end())
            categories.push_back(definition.category);
    for (const auto category : categories)
        for (size_t i = 0; i < catalog.size(); ++i)
            if (catalog[i].category == category)
                entries.push_back(Kind{static_cast<uint16_t>(i)});
}

auto entry_details(build_palette_entry entry, std::span<const float> parameters) -> std::string {
    if (const auto* p_part = std::get_if<part_kind>(&entry))
        return fmt::format("{}, {:.0f} kg", part_definition(*p_part).name, part_mass({
                                                                               .kind       = *p_part,
                                                                               .parameters = {parameters.begin(), parameters.end()}
        }));
    const auto& definition = connection_kind_definition_of(std::get<connection_kind>(entry));
    auto        details    = fmt::format("{}, {:g} kg/m, up to {:g} m", definition.name, definition.linear_density, definition.length_maximum);
    if (const auto& power = definition.power)
        details += power->current == power_current::ac ? fmt::format("\n{:g} V AC, {} phases, grid reach {:g} m", power->voltage, power->phases, power->reach)
                                                       : fmt::format("\n{:g} V DC, grid reach {:g} m", power->voltage, power->reach);
    return details;
}
}

auto build_palette_entries() -> const std::vector<build_palette_entry>& {
    static std::map<const compiled_game_content*, std::vector<build_palette_entry>> v_by_content;
    const auto&                                                                     content = game_content();
    auto [found, wz_new]                                                                    = v_by_content.try_emplace(&content);
    if (wz_new) {
        append_by_category<part_kind>(found->second, content.parts);
        append_by_category<connection_kind>(found->second, content.connection_kinds);
    }
    return found->second;
}

auto build_palette_entry_name(build_palette_entry entry) -> std::string_view {
    return std::visit([](auto kind) -> std::string_view { return definition_of(kind).name; }, entry);
}

auto build_palette::prepare(dom_tree& tree, handle_dom_node parent, const graphics::unifont_atlas& atlas, build_palette_entry selected, std::span<const float> parameters, bool wz_rigid, std::span<const std::string> slot_keys, glm::vec2 position) -> void {
    if (auto* p_panel = tree.get(m_panel); p_panel && m_shown == selected && m_wz_rigid == wz_rigid && std::ranges::equal(m_keys, slot_keys)) {
        p_panel->style.position = position;
        if (!std::ranges::equal(m_parameters, parameters)) {
            m_parameters.assign(parameters.begin(), parameters.end());
            tree.get(m_details)->text = to_u32string(entry_details(selected, parameters));
        }
        for (size_t i = 0; i < m_v_sliders.size() && i < parameters.size(); ++i)
            m_v_sliders[i].sync(parameters[i], false);
        return;
    }
    tree.destroy(m_panel);
    m_v_sliders.clear();
    m_shown    = selected;
    m_wz_rigid = wz_rigid;
    m_keys.assign(slot_keys.begin(), slot_keys.end());
    m_parameters.assign(parameters.begin(), parameters.end());
    m_panel = dom_panel(tree, parent, {.position = position, .width_mode = dom_size_mode::fixed, .width = k_palette_width, .background_color = ui_theme::k_panel});
    tree.create_text(U"Parts", {}, {}, m_panel);
    std::string_view category;
    const auto&      palette = build_palette_entries();
    for (size_t slot = 0; slot < palette.size(); ++slot) {
        const auto entry          = palette[slot];
        const auto entry_category = std::visit([](auto kind) -> std::string_view { return definition_of(kind).category; }, entry);
        if (entry_category != category) {
            category = entry_category;
            tree.create_text(to_u32string(category), {.color = ui_theme::k_text_muted}, {}, m_panel);
        }
        const auto key = slot < m_keys.size() && !m_keys[slot].empty() ? m_keys[slot] : std::string{"-"};
        dom_button(tree, m_panel, {.label = to_u32string(fmt::format("{}  {}", key, build_palette_entry_name(entry))), .on_click = [this, entry] { chosen = entry; }, .wz_selected = entry == selected});
    }
    m_details = tree.create_text(to_u32string(entry_details(selected, parameters)), {}, {}, m_panel);
    tree.create_text(to_u32string(std::visit([](auto kind) -> std::string_view { return definition_of(kind).description; }, selected)), {.color = ui_theme::k_text_muted}, {}, m_panel);
    const auto* p_part = std::get_if<part_kind>(&selected);
    if (!p_part)
        return;
    if (part_geometry_of(*p_part, parameters)->hinge)
        dom_button(tree, m_panel, {.label = wz_rigid ? U"Rigid: the hinge holds its angle" : U"Turning: a station steers the hinge", .on_click = [this, wz_rigid] { chosen_rigid = !wz_rigid; }, .wz_selected = wz_rigid});
    const auto ranges = part_parameters(*p_part);
    m_v_sliders.resize(ranges.size());
    for (size_t i = 0; i < ranges.size() && i < parameters.size(); ++i) {
        const auto& range = ranges[i];
        tree.create_text(to_u32string(fmt::format("{} ({})", range.name, range.unit)), {.color = ui_theme::k_text_muted}, {}, m_panel);
        auto& slider     = m_v_sliders[i];
        slider.range     = {range.minimum, range.maximum};
        slider.increment = range.increment;
        slider.decimals  = range.increment < 1 ? 1 : 0;
        slider.on_change = [this, i](float value) {
            auto values       = chosen_parameters.value_or(m_parameters);
            values[i]         = value == 0 ? 0.f : value;
            chosen_parameters = std::move(values);
        };
        slider.create(tree, m_panel, atlas);
        slider.sync(parameters[i], false);
    }
}

auto build_palette::hide(dom_tree& tree, dom_interaction_state& interaction) -> void {
    if (!tree.get(m_panel))
        return;
    interaction.reset(tree);
    tree.destroy(m_panel);
    m_shown.reset();
}
