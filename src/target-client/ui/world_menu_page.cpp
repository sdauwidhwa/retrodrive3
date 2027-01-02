#include "ui/world_menu_page.hpp"
#include "gameplay/script_host.hpp"
#include "ui/dom_widgets.hpp"
#include <charconv>
#include <chrono>
#include <fmt/format.h>
#include <fmt/ranges.h>
#include <format>
#include <random>
#include <ranges>

namespace {
constexpr float k_label_width{190}, k_list_width{260};

constexpr std::array k_carry_names{"Deferred reaction", "Resting reaction"};
constexpr std::array k_loose_item_names{"Piles", "One per stack", "One per item"};
constexpr std::array k_loose_item_descriptions{
    "A drop joins the nearest pile within reach that has room, or starts one.",
    "Each drop lies as its own object.",
    "Each dropped item lies as its own object, a stress test of the vessel system.",
};
constexpr std::array k_carry_descriptions{
    "Local gravity pushes what an actor rests on. Momentum gained in a fall or a jump is owed and "
    "paid on landing, so jumping inside a vessel does not move it.",
    "Only the weight of resting actors pushes the deck. Falls and jumps push the vessel a little.",
};

auto text(dom_tree& tree, handle_dom_node parent, std::string_view value, glm::vec4 color = ui_theme::k_text) -> handle_dom_node {
    return tree.create_text(to_u32string(value), {.color = color, .warn_fractional_glyphs = true}, {}, parent);
}

auto heading(dom_tree& tree, handle_dom_node parent, std::string_view value) -> void {
    text(tree, tree.create_box({.padding_top = ui_theme::k_gap}, parent), value, ui_theme::k_accent);
}

auto button(dom_tree& tree, handle_dom_node parent, std::string_view label, bool wz_selected, std::string_view key, std::function<void()> on_click) -> void {
    const auto node     = dom_button(tree, parent, {.label = to_u32string(label), .on_click = std::move(on_click), .wz_selected = wz_selected}, dom_fit());
    tree.get(node)->key = dom_key(key);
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

auto played(uint64_t tick, const world_engine_settings& engine) -> std::string {
    const auto seconds = static_cast<uint64_t>(engine.ticks_to_seconds(tick));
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

auto decimal_digit(char32_t codepoint) -> char32_t {
    if (codepoint >= U'\uFF10' && codepoint <= U'\uFF19')
        codepoint = codepoint - U'\uFF10' + U'0';
    return codepoint >= U'0' && codepoint <= U'9' ? codepoint : 0;
}

// The tick rate comes first: it is the one engine setting fixed when the world is created.
struct engine_field {
    std::string_view label, detail;
    uint32_t world_engine_settings::* whole{};
    double world_engine_settings::* decimal{};
};
constexpr std::array k_engine_fields{
    engine_field{"Tick rate", "Simulation steps per second, 30 to 240.", &world_engine_settings::tick_game_per_second},
    engine_field{"Vessel limit", "Creating more stops at a limit; lowering one keeps what exists.", &world_engine_settings::vessels},
    engine_field{"Character limit", "", &world_engine_settings::character_walkers},
    engine_field{"Parts per vessel", "", &world_engine_settings::parts_per_vessel},
    engine_field{"Connections per vessel", "Pipes, cables and shafts on one vessel.", &world_engine_settings::connections_per_vessel},
    engine_field{"Grouping interval", "Ticks between checks for splitting simulation groups.", &world_engine_settings::tick_game_grouping},
    engine_field{"Merge margin", "Metres between actors that join one simulation group.", nullptr, &world_engine_settings::group_sim_merge_margin},
    engine_field{"Split margin", "Metres apart before a group splits; larger than the merge margin.", nullptr, &world_engine_settings::group_sim_split_margin},
};
static_assert(k_engine_fields.size() == world_menu_page::k_engine_field_count);

auto decimal_or_point(char32_t codepoint) -> char32_t {
    if (codepoint == U'.' || codepoint == U'\uFF0E')
        return U'.';
    return decimal_digit(codepoint);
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

auto world_menu_page::show(page value, const std::filesystem::path& saves) -> void {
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
    for (size_t i = 0; i < k_engine_fields.size(); ++i) {
        auto& field      = m_engine_fields[i];
        field.max_length = 9;
        field.filter     = k_engine_fields[i].whole ? decimal_digit : decimal_or_point;
        field.on_change  = [this, i] {
            const auto  digits        = to_utf8(m_engine_fields[i].text());
            const auto  end           = digits.data() + digits.size();
            const auto& shown         = k_engine_fields[i];
            const auto  parsed        = shown.whole ? std::from_chars(digits.data(), end, m_options.engine.*shown.whole) : std::from_chars(digits.data(), end, m_options.engine.*shown.decimal);
            m_engine_field_invalid[i] = digits.empty() || parsed.ec != std::errc{} || parsed.ptr != end;
            m_problem.clear();
        };
        field.on_submit = [this] { confirm(); };
    }
    m_character_limit.max_length = 4;
    m_character_limit.filter     = decimal_digit;
    m_character_limit.on_change  = [this] {
        const auto digits            = to_utf8(m_character_limit.text());
        const auto parsed            = std::from_chars(digits.data(), digits.data() + digits.size(), m_options.rules.limit_count_player_character_base);
        m_wz_character_limit_invalid = digits.empty() || parsed.ec != std::errc{} || parsed.ptr != digits.data() + digits.size();
        m_problem.clear();
    };
    m_character_limit.on_submit = [this] { confirm(); };
    m_v_saved.clear();
    if (value == page::load) {
        std::error_code ignored;
        for (const auto& entry : std::filesystem::directory_iterator(saves, ignored))
            if (entry.is_directory(ignored) && path_utf8(entry.path().filename()).starts_with("world-"))
                m_v_saved.push_back({entry.path(), world_label(entry.path()), net::server_session::inspect_world(entry.path())});
        std::ranges::sort(m_v_saved, std::ranges::greater{}, [](const saved_world& item) { return item.directory.filename(); });
    }
    m_options = {};
    if (value == page::create)
        check_data_patches();
    m_list.scroll_to_top();
    select(0);
}

auto world_menu_page::check_data_patches() -> void {
    m_p_content.reset();
    m_script_permissions_notice.clear();
    m_data_problem = refresh_data_patch_choices(m_v_data_patch_choices);
    if (!m_data_problem.empty())
        return;
    try {
        m_p_content = load_game_content(chosen_load_order(m_v_data_patch_choices));
        std::vector<std::string> asked;
        for (const auto& [key, permissions] : requested_script_permissions(*m_p_content))
            asked.push_back(fmt::format("{} ({})", key, fmt::join(permissions | std::views::transform(script_permission_name), ", ")));
        if (!asked.empty())
            m_script_permissions_notice = fmt::format("Creating the world grants these data patches' scripts what they ask for: {}. The world's server_scripts/permissions.json keeps the grants, where they can be taken back.", fmt::join(asked, "; "));
    } catch (const std::exception& error) {
        m_p_content.reset();
        m_data_problem = fmt::format("Data patches: {}", error.what());
    }
}

auto world_menu_page::select(size_t index) -> void {
    m_selected = index;
    if (m_selected < m_v_saved.size())
        m_options = m_v_saved[m_selected].summary.options.value_or(world_options{});
    m_name.set_text(to_u32string(m_options.name));
    m_seed.set_text(hex(m_options.seed));
    for (size_t i = 0; i < k_engine_fields.size(); ++i) {
        const auto& shown = k_engine_fields[i];
        m_engine_fields[i].set_text(to_u32string(shown.whole ? fmt::format("{}", m_options.engine.*shown.whole) : fmt::format("{}", m_options.engine.*shown.decimal)));
        m_engine_field_invalid[i] = false;
    }
    m_character_limit.set_text(to_u32string(fmt::format("{}", m_options.rules.limit_count_player_character_base)));
    m_wz_character_limit_invalid = false;
    m_problem.clear();
    m_detail_view.scroll_to_top();
    m_wz_stale = true;
}

auto world_menu_page::seed_problem() const -> std::string_view {
    return m_page == page::create && m_seed.text().empty() ? "Enter a terrain seed of 1 to 16 hexadecimal digits." : "";
}

auto world_menu_page::typed_options_problem() const -> std::string_view {
    if (m_wz_character_limit_invalid)
        return "Enter the player characters per player as a number.";
    if (std::ranges::contains(m_engine_field_invalid, true))
        return "Enter every engine setting as a number.";
    return world_engine_settings_problem(m_options.engine);
}

auto world_menu_page::confirm() -> void {
    m_options.name = to_utf8(trimmed(m_name.text()));
    if (!typed_options_problem().empty())
        return;
    if (m_page == page::create)
        check_data_patches();
    if (m_page == page::create && seed_problem().empty() && m_p_content)
        m_request = request{{}, m_options, m_p_content};
    else if (m_page == page::load && m_selected < m_v_saved.size() && m_v_saved[m_selected].summary.options)
        m_request = request{m_v_saved[m_selected].directory, m_options};
}

auto world_menu_page::prepare(dom_tree& tree, handle_dom_node parent, const graphics::unifont_atlas& atlas, dom_interaction_state& interaction) -> void {
    if (m_p_tree != &tree)
        hide(interaction);
    m_p_tree  = &tree;
    m_p_atlas = &atlas;
    if (!tree.get(m_root) || m_built != m_page)
        rebuild(parent, interaction);
    if (std::exchange(m_wz_stale, false))
        fill();
    if (auto* p_status = tree.get(m_status))
        p_status->text = to_u32string(!m_problem.empty()                                  ? std::string_view{m_problem}
                                      : !seed_problem().empty()                           ? seed_problem()
                                      : m_page == page::create && !m_data_problem.empty() ? std::string_view{m_data_problem}
                                                                                          : typed_options_problem());
    if (m_page == page::create)
        dom_button_set(tree, m_confirm, {.label = U"Create", .on_click = [this] { confirm(); }, .wz_enabled = seed_problem().empty() && m_p_content && typed_options_problem().empty()});
    else {
        const bool wz_loadable = m_selected < m_v_saved.size() && m_v_saved[m_selected].summary.options && typed_options_problem().empty();
        dom_button_set(tree, m_confirm, {.label = U"Load", .on_click = [this] { confirm(); }, .wz_enabled = wz_loadable});
    }
}

auto world_menu_page::hide(dom_interaction_state& interaction) -> void {
    if (m_p_tree && m_p_tree->get(m_root)) {
        interaction.reset(*m_p_tree);
        m_p_tree->destroy(m_root);
    }
    m_root = {};
}

auto world_menu_page::rebuild(handle_dom_node parent, dom_interaction_state& interaction) -> void {
    auto& tree = *m_p_tree;
    interaction.reset(tree);
    tree.destroy(m_root);
    m_root           = tree.create_box({.flex_grow = 1}, parent);
    const auto panel = dom_panel(tree, m_root, {.flex_grow = 1});
    const auto body  = dom_row(tree, panel, {.flex_grow = 1});
    if (m_page == page::load)
        m_list.create(tree, body, {.width_mode = dom_size_mode::fixed, .width = k_list_width, .flex_shrink = 0, .background_color = ui_theme::k_inset});
    m_detail_view.create(tree, body, {.flex_grow = 1});
    m_detail                               = m_detail_view.content();
    tree.get(m_detail)->style.gap          = ui_theme::k_gap;
    tree.get(m_detail)->style.padding_left = ui_theme::k_gap;
    const auto footer                      = dom_row(tree, panel);
    m_status                               = dom_caption(tree, footer, "", ui_theme::k_error);
    m_confirm                              = dom_button(tree, footer, {}, dom_fit());
    m_built                                = m_page;
    m_wz_stale                             = true;
}

auto world_menu_page::fill() -> void {
    auto& tree = *m_p_tree;
    dom_clear_children(tree, m_detail);
    if (m_page == page::create) {
        add_options(m_detail, true);
        return;
    }
    dom_clear_children(tree, m_list.content());
    if (m_v_saved.empty()) {
        text(tree, m_detail, "No saved worlds yet.", ui_theme::k_text_muted);
        return;
    }
    for (size_t i = 0; i < m_v_saved.size(); ++i) {
        const auto& item = m_v_saved[i];
        dom_list_item(tree, m_list.content(), item.label(), item.summary.options ? played(item.summary.tick, item.summary.options->engine) : "can't load", i == m_selected, path_utf8(item.directory.filename()), [this, i] { select(i); });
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
    text(tree, m_detail, fmt::format("Played {}: {}, {}.", played(summary.tick, summary.options->engine), counted(summary.vessels, "vessel", "vessels"), counted(summary.character_walkers, "character", "characters")), ui_theme::k_text_muted);
    add_options(m_detail, false);
}

auto world_menu_page::add_options(handle_dom_node parent, bool wz_fixed_editable) -> void {
    auto& tree = *m_p_tree;
    heading(tree, parent, "Fixed when the world is created");
    const auto seed = dom_row(tree, parent);
    dom_caption(tree, seed, "Terrain seed", ui_theme::k_text, k_label_width);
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
        dom_caption(tree, seed, fmt::format("{:X}", m_options.seed), ui_theme::k_text);
    const auto carry = dom_row(tree, parent);
    dom_caption(tree, carry, "Carry model", ui_theme::k_text, k_label_width);
    const auto chosen = std::to_underlying(m_options.carry);
    if (wz_fixed_editable)
        for (size_t i = 0; i < k_carry_names.size(); ++i)
            button(tree, carry, k_carry_names[i], i == chosen, fmt::format("carry/{}", i), [this, i] {
                m_options.carry = static_cast<carry_model>(i);
                m_wz_stale      = true;
            });
    else
        dom_caption(tree, carry, k_carry_names[chosen], ui_theme::k_text);
    text(tree, parent, k_carry_descriptions[chosen], ui_theme::k_text_muted);
    const auto patches = dom_row(tree, parent);
    dom_caption(tree, patches, "Data patches", ui_theme::k_text, k_label_width);
    if (wz_fixed_editable) {
        dom_caption(tree, patches, "Load from top to bottom; later ones override earlier ones, and each loads after those it depends on.", ui_theme::k_text_muted);
        add_data_patch_choice_rows(tree, parent, m_v_data_patch_choices, false, [this] {
            check_data_patches();
            m_problem.clear();
            m_wz_stale = true;
        });
        if (!m_script_permissions_notice.empty())
            text(tree, parent, m_script_permissions_notice, ui_theme::k_error);
    } else
        dom_caption(tree, patches, fmt::format("{}", fmt::join(m_v_saved[m_selected].summary.data_patches, ", ")), ui_theme::k_text);

    heading(tree, parent, wz_fixed_editable ? "Can change later" : "Can change before loading");
    const auto name = dom_row(tree, parent);
    dom_caption(tree, name, "Name", ui_theme::k_text, k_label_width);
    tree.get(m_name.create(tree, name, *m_p_atlas, {.flex_grow = 1}))->key = dom_key("name");
    const auto toggle                                                      = [&](std::string_view label, std::string_view detail, bool& value) {
        const auto row = dom_row(tree, parent);
        dom_caption(tree, row, label, ui_theme::k_text, k_label_width);
        button(tree, row, value ? "Allowed" : "Not allowed", value, fmt::format("allow/{}", label), [this, p_value = &value] {
            *p_value   = !*p_value;
            m_wz_stale = true;
        });
        dom_caption(tree, row, detail, ui_theme::k_text_muted);
    };
    toggle("Debug free camera", "For testing: a free camera that builds anywhere, creates vessels, characters and items where it is, and digs terrain. Without it, players build only within reach of their characters.", m_options.allowed_control_modes.wz_debug_free_camera);
    toggle("Piloting", "Players fly their vessels, walk their characters and move their items.", m_options.allowed_control_modes.piloting);
    toggle("Player versus player", "Player factions may set each other hostile.", m_options.rules.wz_player_versus_player);
    toggle("Free construction", "Building takes no materials; otherwise a character within 10 m of the part pays for it.", m_options.rules.wz_free_construction);
    const auto loose = dom_row(tree, parent);
    dom_caption(tree, loose, "Dropped items", ui_theme::k_text, k_label_width);
    const auto lying = std::to_underlying(m_options.rules.loose_items);
    for (size_t i = 0; i < k_loose_item_names.size(); ++i)
        button(tree, loose, k_loose_item_names[i], i == lying, fmt::format("loose/{}", i), [this, i] {
            m_options.rules.loose_items = static_cast<loose_item_grouping>(i);
            m_wz_stale                  = true;
        });
    dom_caption(tree, loose, k_loose_item_descriptions[lying], ui_theme::k_text_muted);
    const auto characters = dom_row(tree, parent);
    dom_caption(tree, characters, "Player characters", ui_theme::k_text, k_label_width);
    tree.get(m_character_limit.create(tree, characters, *m_p_atlas, {.width_mode = dom_size_mode::fixed, .width = 100, .flex_shrink = 0}))->key = dom_key("rules/characters");
    dom_caption(tree, characters, "Each player may have this many; lowering it keeps what exists.", ui_theme::k_text_muted);

    heading(tree, parent, "Engine settings");
    text(tree, parent, "These change how the engine runs, not how the game plays. Higher limits and wider margins cost performance, and unsuitable values can make the simulation misbehave. Change them only for a reason.", ui_theme::k_error);
    for (size_t i = 0; i < k_engine_fields.size(); ++i) {
        const auto row = dom_row(tree, parent);
        dom_caption(tree, row, k_engine_fields[i].label, ui_theme::k_text, k_label_width);
        if (i == 0 && !wz_fixed_editable)
            dom_caption(tree, row, fmt::format("{}", m_options.engine.tick_game_per_second), ui_theme::k_text, 100);
        else
            tree.get(m_engine_fields[i].create(tree, row, *m_p_atlas, {.width_mode = dom_size_mode::fixed, .width = 100, .flex_shrink = 0}))->key = dom_key(fmt::format("engine/{}", i));
        dom_caption(tree, row, i == 0 ? fmt::format("{}{}", k_engine_fields[i].detail, wz_fixed_editable ? " Fixed once the world is created." : " Fixed when the world was created.") : std::string{k_engine_fields[i].detail}, ui_theme::k_text_muted);
    }
}
