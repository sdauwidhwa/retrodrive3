#include "ui/build_window.hpp"
#include "gameplay/game_content.hpp"
#include "ui/canvas.hpp"
#include "ui/dom_widgets.hpp"
#include <numbers>

namespace {
constexpr float k_list_width = 230;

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
        if (!definition.category.empty() && std::ranges::find(categories, definition.category) == categories.end())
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

// Pitch, yaw and roll in degrees, about the vessel's X, Y and Z: yaw first, then pitch, then roll.
auto angles_of(glm::quat rotation) -> glm::vec3 {
    const auto m = glm::mat3_cast(rotation);
    return glm::degrees(glm::vec3{std::asin(std::clamp(-m[2][1], -1.f, 1.f)), std::atan2(m[2][0], m[2][2]), std::atan2(m[0][1], m[1][1])});
}
auto rotation_of(glm::vec3 degrees) -> glm::quat {
    const auto r = glm::radians(degrees);
    return glm::normalize(glm::angleAxis(r.y, glm::vec3{0, 1, 0}) * glm::angleAxis(r.x, glm::vec3{1, 0, 0}) * glm::angleAxis(r.z, glm::vec3{0, 0, 1}));
}
auto heading(dom_tree& tree, handle_dom_node parent, std::string_view value) -> void {
    tree.create_text(to_u32string(value), {.color = ui_theme::k_text_muted}, {.padding_top = ui_theme::k_gap}, parent);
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

auto build_window::prepare(dom_tree& tree, handle_dom_node parent, const graphics::unifont_atlas& atlas, const build_options& options, const build_window_keys& keys, glm::vec2 extent, dom_interaction_state& interaction) -> void {
    if (m_window.bounds.size == glm::vec2{}) {
        m_window.bounds = {
            {std::max(16.0f, extent.x - 900), 80},
            {640, std::max(300.0f, std::min(640.0f, extent.y - 140))}
        };
        m_window.minimum = {480, 300};
    }
    if (!interaction.wz_dragging())
        m_window.cancel_drag();
    if (!tree.get(m_window.frame())) {
        m_window.raise();
        m_shown.reset();
    }
    m_current        = options;
    auto shape       = options;
    shape.rotation   = {1, 0, 0, 0};
    shape.parameters = {};
    if (m_shown != shape || m_keys != keys) {
        if (!m_shown || m_shown->choice != shape.choice)
            m_details.scroll_to_top();
        m_shown = shape;
        m_keys  = keys;
        rebuild(tree, parent, atlas, extent, interaction);
    }
    if (tree.get(m_mass) && m_mass_parameters != options.parameters) {
        m_mass_parameters      = options.parameters;
        tree.get(m_mass)->text = to_u32string(entry_details(options.choice, options.parameters));
    }
    const auto angles = angles_of(options.rotation);
    for (size_t i = 0; i < m_v_angles.size(); ++i)
        m_v_angles[i].sync(angles[i], false);
    for (size_t i = 0; i < m_v_parameters.size() && i < options.parameters.size(); ++i)
        m_v_parameters[i].sync(options.parameters[i], false);
    m_window.layout(tree, extent);
}

auto build_window::hide(dom_tree& tree, dom_interaction_state& interaction) -> void {
    if (!tree.get(m_window.frame()))
        return;
    interaction.reset(tree);
    tree.destroy(m_window.frame());
    m_window.cancel_drag();
    m_shown.reset();
}

auto build_window::change(const std::function<void(build_options&)>& edit) -> void {
    auto next = changed.value_or(m_current);
    edit(next);
    changed = std::move(next);
}

auto build_window::rebuild(dom_tree& tree, handle_dom_node parent, const graphics::unifont_atlas& atlas, glm::vec2 extent, dom_interaction_state& interaction) -> void {
    interaction.reset(tree);
    tree.destroy(m_window.frame());
    m_window.cancel_drag();
    m_v_angles.clear();
    m_v_parameters.clear();
    m_mass_parameters = m_current.parameters;
    m_window.create(tree, parent, U"Build", std::nullopt, {.on_close = [this] { open = false; }});
    const auto body = dom_row(tree, m_window.content(), {.flex_grow = 1});

    m_list.create(tree, body, {.width_mode = dom_size_mode::fixed, .width = k_list_width, .flex_shrink = 0, .background_color = ui_theme::k_inset});
    std::string_view category;
    const auto&      palette = build_palette_entries();
    for (size_t slot = 0; slot < palette.size(); ++slot) {
        const auto entry          = palette[slot];
        const auto entry_category = std::visit([](auto kind) -> std::string_view { return definition_of(kind).category; }, entry);
        if (entry_category != category) {
            category = entry_category;
            heading(tree, m_list.content(), category);
        }
        const auto key = slot < m_keys.slots.size() ? m_keys.slots[slot] : std::string{};
        dom_list_item(tree, m_list.content(), build_palette_entry_name(entry), key, entry == m_current.choice, fmt::format("build/{}", slot), [this, entry] { change([entry](build_options& o) { o.choice = entry; }); });
    }

    const auto panel = dom_panel(tree, body, {.flex_grow = 1});
    m_details.create(tree, panel, {.flex_grow = 1});
    const auto details           = m_details.content();
    tree.get(details)->style.gap = ui_theme::k_gap;
    m_mass                       = tree.create_text(to_u32string(entry_details(m_current.choice, m_current.parameters)), {}, {}, details);
    tree.create_text(to_u32string(std::visit([](auto kind) -> std::string_view { return definition_of(kind).description; }, m_current.choice)), {.color = ui_theme::k_text_muted}, {}, details);
    const auto* p_part = std::get_if<part_kind>(&m_current.choice);
    if (p_part) {
        heading(tree, details, "Rotation, about the vessel's axes");
        const std::array<std::string_view, 3> names{"Pitch", "Yaw", "Roll"};
        const std::array<std::string, 3>      axis_keys{m_keys.pitch, m_keys.yaw, m_keys.roll};
        m_v_angles.resize(3);
        for (size_t i = 0; i < 3; ++i) {
            tree.create_text(to_u32string(fmt::format("{} (degrees; hold {})", names[i], axis_keys[i])), {.color = ui_theme::k_text_muted}, {}, details);
            const auto row = dom_row(tree, details);
            glm::vec3  axis{};
            axis[static_cast<int>(i)] = 1;
            dom_button(tree, row, {.label = U"-90", .on_click = [this, axis] { change([axis](build_options& o) { o.rotation = glm::normalize(glm::angleAxis(-glm::half_pi<float>(), axis) * o.rotation); }); }}, dom_fit());
            auto& slider     = m_v_angles[i];
            slider.range     = i == 0 ? dom_slider_range{-90, 90} : dom_slider_range{-180, 180};
            slider.increment = 1;
            slider.decimals  = 0;
            slider.on_change = [this, i](float value) {
                change([i, value](build_options& o) {
                    auto angles                 = angles_of(o.rotation);
                    angles[static_cast<int>(i)] = value;
                    o.rotation                  = rotation_of(angles);
                });
            };
            slider.create(tree, row, atlas, {.flex_grow = 1});
            dom_button(tree, row, {.label = U"+90", .on_click = [this, axis] { change([axis](build_options& o) { o.rotation = glm::normalize(glm::angleAxis(glm::half_pi<float>(), axis) * o.rotation); }); }}, dom_fit());
        }
        dom_button(tree, details, {.label = to_u32string(fmt::format("Reset rotation ({})", m_keys.reset)), .on_click = [this] { change([](build_options& o) { o.rotation = {1, 0, 0, 0}; }); }}, dom_fit());

        heading(tree, details, "Placement");
        dom_button(tree, details, {.label = to_u32string(fmt::format("Center on the aimed face (or hold {})", m_keys.center)), .on_click = [this] { change([](build_options& o) { o.wz_centered = !o.wz_centered; }); }, .wz_selected = m_current.wz_centered}, dom_fit());
        if (wz_fits_between_mounts(*p_part))
            dom_button(tree, details, {.label = to_u32string(fmt::format("Fit between two free hull ends (or {} on the first)", m_keys.fit)), .on_click = [this] { change([](build_options& o) { o.wz_fit = !o.wz_fit; }); }, .wz_selected = m_current.wz_fit}, dom_fit());
        if (part_geometry_of(*p_part, m_current.parameters)->hinge)
            dom_button(tree, details, {.label = m_current.wz_rigid ? U"Rigid: the hinge holds its angle" : U"Turning: a seat steers the hinge", .on_click = [this] { change([](build_options& o) { o.wz_rigid = !o.wz_rigid; }); }, .wz_selected = m_current.wz_rigid}, dom_fit());

        const auto ranges = part_parameters(*p_part);
        if (!ranges.empty())
            heading(tree, details, "Shape");
        m_v_parameters.resize(ranges.size());
        for (size_t i = 0; i < ranges.size() && i < m_current.parameters.size(); ++i) {
            const auto& range = ranges[i];
            tree.create_text(to_u32string(fmt::format("{} ({})", range.name, range.unit)), {.color = ui_theme::k_text_muted}, {}, details);
            auto& slider     = m_v_parameters[i];
            slider.range     = {range.minimum, range.maximum};
            slider.increment = range.increment;
            slider.decimals  = range.increment < 1 ? 1 : 0;
            slider.on_change = [this, i](float value) { change([i, value](build_options& o) { o.parameters[i] = value == 0 ? 0.f : value; }); };
            slider.create(tree, details, atlas);
        }
    }
    heading(tree, details, "On built parts, aimed at");
    tree.create_text(to_u32string(fmt::format("{}: remove the part", m_keys.remove)), {}, {}, details);
    tree.create_text(to_u32string(fmt::format("{}: attach a loose part touching this vessel where it stands, or detach a part of it as a loose one", m_keys.attach)), {}, {}, details);
    m_window.layout(tree, extent);
}
