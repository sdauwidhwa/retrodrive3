#include "ui/world_window.hpp"
#include "ui/dom_widgets.hpp"
#include <charconv>
#include <chrono>
#include <fmt/format.h>
#include <format>
#include <random>

namespace {
constexpr float k_label_width{190}, k_list_width{260};

constexpr std::array k_carry_names{"Deferred reaction", "Resting reaction", "Interior copies"};
constexpr std::array k_carry_descriptions{
    "Local gravity pushes what an actor rests on. Momentum gained in a fall or a jump is owed and "
    "paid on landing, so jumping inside a vessel does not move it.",
    "Only the weight of resting actors pushes the deck. Falls and jumps push the vessel a little.",
    "Each carrier simulates its interior in its own coordinates. Contents feel nothing of the "
    "vessel's motion and never push it.",
};

auto text(dom_tree& tree, handle_dom_node parent, std::string_view value, glm::vec4 color = ui_theme::k_text) -> handle_dom_node {
    return tree.create_text(to_u32string(value), {.color = color, .warn_fractional_glyphs = true}, {}, parent);
}

// Text lined up with the label of a button beside it. Zero width fills the row.
auto caption(dom_tree& tree, handle_dom_node parent, std::string_view value, glm::vec4 color, float width = 0) -> handle_dom_node {
    const auto box = tree.create_box({.width_mode = width > 0 ? dom_size_mode::fixed : dom_size_mode::auto_size, .width = width, .padding_top = ui_theme::k_button_padding_y, .flex_grow = width > 0 ? 0.0f : 1.0f, .flex_shrink = width > 0 ? 0.0f : 1.0f}, parent);
    return text(tree, box, value, color);
}

auto heading(dom_tree& tree, handle_dom_node parent, std::string_view value) -> void {
    text(tree, tree.create_box({.padding_top = ui_theme::k_gap}, parent), value, ui_theme::k_accent);
}

auto fit() -> dom_style { return {.width_mode = dom_size_mode::fit, .flex_shrink = 0}; }

auto button(dom_tree& tree, handle_dom_node parent, std::string_view label, bool wz_selected, std::string_view key, std::function<void()> on_click) -> void {
    const auto node     = dom_button(tree, parent, {.label = to_u32string(label), .on_click = std::move(on_click), .wz_selected = wz_selected}, fit());
    tree.get(node)->key = dom_key(key);
}

auto clear(dom_tree& tree, handle_dom_node node) -> void {
    if (auto* p_node = tree.get(node))
        while (!p_node->v_children.empty())
            tree.destroy(p_node->v_children.back());
}

// A row that selects something: a label, and muted detail at its right.
auto list_item(dom_tree& tree, handle_dom_node parent, std::string_view label, std::string_view detail, bool wz_selected, std::string_view key, std::function<void()> on_click) -> void {
    const auto item          = tree.create_box({.padding_left     = ui_theme::k_button_padding_x,
                                                .padding_right    = ui_theme::k_button_padding_x,
                                                .padding_top      = ui_theme::k_button_padding_y,
                                                .padding_bottom   = ui_theme::k_button_padding_y,
                                                .stack_direction  = dom_stack_direction::row,
                                                .gap              = ui_theme::k_gap,
                                                .background_color = wz_selected ? ui_theme::k_selected : glm::vec4{},
                                                .highlight_color  = ui_theme::k_hover,
                                                .wz_focusable     = true},
                                               parent);
    tree.get(item)->on_click = std::move(on_click);
    tree.get(item)->key      = dom_key(key);
    tree.create_text(to_u32string(label), {.warn_fractional_glyphs = true}, {.flex_grow = 1}, item);
    tree.create_text(to_u32string(detail), {.color = ui_theme::k_text_muted, .warn_fractional_glyphs = true}, {.width_mode = dom_size_mode::fit}, item);
}

// Menu-created slots are named after their creation time in microseconds.
auto world_label(const std::filesystem::path& directory) -> std::string {
    const auto name = path_utf8(directory.filename());
    uint64_t   stamp{};
    const auto end = name.data() + name.size();
    if (!name.starts_with("world-") || std::from_chars(name.data() + 6, end, stamp).ptr != end)
        return name;
    const auto time = std::chrono::floor<std::chrono::seconds>(std::chrono::sys_time<std::chrono::microseconds>{std::chrono::microseconds{stamp}});
    try {
        return std::format("{:%Y-%m-%d %H:%M}", std::chrono::zoned_time{std::chrono::current_zone(), time});
    } catch (const std::exception&) {
        return std::format("{:%Y-%m-%d %H:%M} UTC", time);
    }
}

auto played(uint64_t tick) -> std::string {
    const auto seconds = tick / k_tick_game_per_second;
    if (seconds >= 3600)
        return fmt::format("{} h {:02} min", seconds / 3600, seconds / 60 % 60);
    if (seconds >= 60)
        return fmt::format("{} min", seconds / 60);
    return fmt::format("{} s", seconds);
}

auto counted(size_t count, std::string_view one, std::string_view many) -> std::string {
    return fmt::format("{} {}", count, count == 1 ? one : many);
}

auto hex(uint64_t value) -> std::u32string { return to_u32string(fmt::format("{:X}", value)); }

// Hexadecimal digits in upper case, full-width ones from an input method included.
auto hex_digit(char32_t codepoint) -> char32_t {
    if (codepoint >= U'\uFF10' && codepoint <= U'\uFF19')
        codepoint = codepoint - U'\uFF10' + U'0';
    else if ((codepoint >= U'\uFF21' && codepoint <= U'\uFF26') || (codepoint >= U'\uFF41' && codepoint <= U'\uFF46'))
        codepoint = (codepoint - U'\uFF21') % 0x20 + U'A';
    if (codepoint >= U'a' && codepoint <= U'f')
        codepoint -= U'a' - U'A';
    return (codepoint >= U'0' && codepoint <= U'9') || (codepoint >= U'A' && codepoint <= U'F') ? codepoint : 0;
}

auto trimmed(std::u32string_view text) -> std::u32string_view {
    const auto space = [](char32_t codepoint) { return codepoint == U' ' || codepoint == U'\u3000'; };
    while (!text.empty() && space(text.front()))
        text.remove_prefix(1);
    while (!text.empty() && space(text.back()))
        text.remove_suffix(1);
    return text;
}
}

auto world_window::show(page value, const std::filesystem::path& saves) -> void {
    open               = true;
    m_page             = value;
    m_name.placeholder = U"Untitled";
    m_name.max_length  = 48;
    m_name.on_change   = [this] {
        m_options.name = to_utf8(m_name.text());
        m_problem.clear();
    };
    m_name.on_submit  = [this] { confirm(); };
    m_seed.max_length = 16;
    m_seed.filter     = hex_digit;
    m_seed.on_change  = [this] {
        const auto digits = to_utf8(m_seed.text());
        std::from_chars(digits.data(), digits.data() + digits.size(), m_options.seed, 16);
        m_problem.clear();
    };
    m_seed.on_submit = [this] { confirm(); };
    m_v_saved.clear();
    if (value == page::load) {
        std::error_code ignored;
        for (const auto& entry : std::filesystem::directory_iterator(saves, ignored))
            if (entry.is_directory(ignored) && path_utf8(entry.path().filename()).starts_with("world-"))
                m_v_saved.push_back({entry.path(), world_label(entry.path()), net::server_session::inspect_world(entry.path())});
        std::ranges::sort(m_v_saved, std::ranges::greater{}, [](const saved_world& item) { return item.directory.filename(); });
    }
    m_options = {};
    select(0);
}

auto world_window::select(size_t index) -> void {
    m_selected = index;
    if (m_selected < m_v_saved.size())
        m_options = m_v_saved[m_selected].summary.options.value_or(world_options{});
    m_name.set_text(to_u32string(m_options.name));
    m_seed.set_text(hex(m_options.seed));
    m_problem.clear();
    m_wz_stale = true;
}

auto world_window::seed_problem() const -> std::string_view {
    return m_page == page::create && m_seed.text().empty() ? "Enter a terrain seed of 1 to 16 hexadecimal digits." : "";
}

auto world_window::confirm() -> void {
    m_options.name = to_utf8(trimmed(m_name.text()));
    if (m_page == page::create && seed_problem().empty())
        m_request = request{{}, m_options};
    else if (m_page == page::load && m_selected < m_v_saved.size() && m_v_saved[m_selected].summary.options)
        m_request = request{m_v_saved[m_selected].directory, m_options};
}

auto world_window::prepare(dom_tree& tree, handle_dom_node parent, glm::vec2 extent, const graphics::unifont_atlas& atlas, dom_interaction_state& interaction) -> void {
    if (m_p_tree != &tree)
        hide(interaction);
    m_p_tree  = &tree;
    m_p_atlas = &atlas;
    if (m_window.bounds.size == glm::vec2{}) {
        m_window.bounds = {
            {std::max(16.0f, (extent.x - 820) / 2), 60             },
            {820,            std::min(460.0f,       extent.y - 100)}
        };
        m_window.minimum = {600, 320};
    }
    if (!interaction.wz_dragging())
        m_window.cancel_drag();
    if (!tree.get(m_window.frame()) || m_built != m_page)
        rebuild(parent, extent, interaction);
    if (std::exchange(m_wz_stale, false))
        fill();
    if (auto* p_status = tree.get(m_status))
        p_status->text = to_u32string(m_problem.empty() ? seed_problem() : m_problem);
    if (m_page == page::create)
        dom_button_set(tree, m_confirm, {.label = U"Create", .on_click = [this] { confirm(); }, .wz_enabled = seed_problem().empty()});
    else {
        const bool wz_loadable = m_selected < m_v_saved.size() && m_v_saved[m_selected].summary.options;
        dom_button_set(tree, m_confirm, {.label = U"Load", .on_click = [this] { confirm(); }, .wz_enabled = wz_loadable});
    }
    m_window.layout(tree, extent);
}

auto world_window::hide(dom_interaction_state& interaction) -> void {
    if (!m_p_tree || !m_p_tree->get(m_window.frame()))
        return;
    interaction.reset(*m_p_tree);
    m_p_tree->destroy(m_window.frame());
    m_window.cancel_drag();
}

auto world_window::rebuild(handle_dom_node parent, glm::vec2 extent, dom_interaction_state& interaction) -> void {
    auto& tree = *m_p_tree;
    interaction.reset(tree);
    tree.destroy(m_window.frame());
    m_window.cancel_drag();
    m_window.create(tree, parent, m_page == page::create ? U"New World" : U"Load World", 150, {.on_close = [this] { open = false; }});
    const auto panel = dom_panel(tree, m_window.content(), {.flex_grow = 1});
    const auto body  = dom_row(tree, panel, {.flex_grow = 1});
    if (m_page == page::load)
        m_list.create(tree, body, {.width_mode = dom_size_mode::fixed, .width = k_list_width, .flex_shrink = 0, .background_color = ui_theme::k_inset});
    m_detail_view.create(tree, body, {.flex_grow = 1});
    m_detail                               = m_detail_view.content();
    tree.get(m_detail)->style.gap          = ui_theme::k_gap;
    tree.get(m_detail)->style.padding_left = ui_theme::k_gap;
    const auto footer                      = dom_row(tree, panel);
    m_status                               = caption(tree, footer, "", ui_theme::k_error);
    m_confirm                              = dom_button(tree, footer, {}, fit());
    m_built                                = m_page;
    m_wz_stale                             = true;
    m_window.layout(tree, extent);
}

auto world_window::fill() -> void {
    auto& tree = *m_p_tree;
    clear(tree, m_detail);
    if (m_page == page::create) {
        add_options(m_detail, true);
        return;
    }
    clear(tree, m_list.content());
    if (m_v_saved.empty()) {
        text(tree, m_detail, "No saved worlds yet.", ui_theme::k_text_muted);
        return;
    }
    for (size_t i = 0; i < m_v_saved.size(); ++i) {
        const auto& item = m_v_saved[i];
        list_item(tree, m_list.content(), item.label(), item.summary.options ? played(item.summary.tick) : "can't load", i == m_selected, path_utf8(item.directory.filename()), [this, i] { select(i); });
    }
    const auto& shown  = m_v_saved[m_selected];
    const auto  folder = path_utf8(shown.directory.filename());
    heading(tree, m_detail, shown.label());
    text(tree, m_detail, shown.label() == shown.created ? folder : fmt::format("Created {}, in {}", shown.created, folder), ui_theme::k_text_muted);
    if (!shown.summary.options) {
        text(tree, m_detail, shown.summary.problem, ui_theme::k_error);
        return;
    }
    const auto& summary = shown.summary;
    text(tree, m_detail, fmt::format("Played {}: {}, {}, {}.", played(summary.tick), counted(summary.vessels, "vessel", "vessels"), counted(summary.character_walkers, "character", "characters"), counted(summary.cargo_crates, "crate", "crates")), ui_theme::k_text_muted);
    add_options(m_detail, false);
}

auto world_window::add_options(handle_dom_node parent, bool wz_fixed_editable) -> void {
    auto& tree = *m_p_tree;
    heading(tree, parent, "Fixed when the world is created");
    const auto seed = dom_row(tree, parent);
    caption(tree, seed, "Terrain seed", ui_theme::k_text, k_label_width);
    if (wz_fixed_editable) {
        const auto field     = m_seed.create(tree, seed, *m_p_atlas, {.width_mode = dom_size_mode::fixed, .width = 160, .flex_shrink = 0});
        tree.get(field)->key = dom_key("seed");
        const auto use       = [this](uint64_t value) {
            m_options.seed = value;
            m_seed.set_text(hex(value));
            m_problem.clear();
        };
        button(tree, seed, "Default", false, "seed/default", [use] { use(k_default_world_seed); });
        button(tree, seed, "Random", false, "seed/random", [use] {
            std::random_device random;
            use(uint64_t{random()} << 32 | random());
        });
    } else
        caption(tree, seed, fmt::format("{:X}", m_options.seed), ui_theme::k_text);
    const auto carry = dom_row(tree, parent);
    caption(tree, carry, "Carry model", ui_theme::k_text, k_label_width);
    const auto chosen = std::to_underlying(m_options.carry);
    if (wz_fixed_editable)
        for (size_t i = 0; i < k_carry_names.size(); ++i)
            button(tree, carry, k_carry_names[i], i == chosen, fmt::format("carry/{}", i), [this, i] {
                m_options.carry = static_cast<carry_model>(i);
                m_wz_stale      = true;
            });
    else
        caption(tree, carry, k_carry_names[chosen], ui_theme::k_text);
    text(tree, parent, k_carry_descriptions[chosen], ui_theme::k_text_muted);

    heading(tree, parent, wz_fixed_editable ? "Can change later" : "Can change before loading");
    const auto name = dom_row(tree, parent);
    caption(tree, name, "Name", ui_theme::k_text, k_label_width);
    tree.get(m_name.create(tree, name, *m_p_atlas, {.flex_grow = 1}))->key = dom_key("name");
    const auto toggle                                                      = [&](std::string_view label, std::string_view detail, bool& value) {
        const auto row = dom_row(tree, parent);
        caption(tree, row, label, ui_theme::k_text, k_label_width);
        button(tree, row, value ? "Allowed" : "Not allowed", value, fmt::format("allow/{}", label), [this, p_value = &value] {
            *p_value   = !*p_value;
            m_wz_stale = true;
        });
        caption(tree, row, detail, ui_theme::k_text_muted);
    };
    toggle("Spectating and building", "Free camera, building, and creating vessels, characters, crates and items.", m_options.allowed_control_modes.spectator);
    toggle("Piloting", "Players fly their vessels, walk their characters and move their items.", m_options.allowed_control_modes.piloting);
}
