#include "ui/game_data_editor.hpp"
#include "ui/dom_widgets.hpp"
#include "utils/serial/serial.hpp"
#include "utils/utf8.hpp"
#include <charconv>
#include <fmt/format.h>
#include <fmt/ranges.h>
#include <ranges>

namespace {
constexpr float     k_label_width{240}, k_list_width{320}, k_indent{16}, k_number_width{90}, k_unit_width{56};
constexpr float     k_type_width{150}, k_cell_width{220}, k_cell_number_width{60}, k_mark_width{8};
constexpr size_t    k_picker_rows{40};
// Column cells: the value that wins, one overridden later, and values set by data patches that do
// not depend on each other.
constexpr glm::vec4 k_wins_color = ui_theme::k_selected, k_overridden_color = ui_theme::k_button, k_conflict_color{0.42f, 0.16f, 0.16f, 1};

constexpr std::array<std::string_view, k_game_data_catalog_count> k_catalog_names{"Parts", "Connections", "Items", "Actors", "Deposit resources", "Biomes", "Tree species"};

template <class Record>
auto record_name(const Record& record) -> std::string_view {
    if constexpr (requires { record.name; })
        return record.name;
    else if constexpr (requires { record.finite_name; })
        return record.finite_name;
    else
        return {};
}

struct entry_editor_name {
    std::string editor_name;
};

auto label_of(std::string_view member) -> std::string {
    if (member.starts_with("wz_"))
        member.remove_prefix(3);
    std::string out{member};
    std::ranges::replace(out, '_', ' ');
    if (!out.empty() && out[0] >= 'a' && out[0] <= 'z')
        out[0] = static_cast<char>(out[0] - 'a' + 'A');
    return out;
}

auto lowercase(std::string text) -> std::string {
    for (auto& c : text)
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c - 'A' + 'a');
    return text;
}

template <class T>
constexpr auto notes_of() {
    if constexpr (requires { game_data_notes(static_cast<const T*>(nullptr)); })
        return game_data_notes(static_cast<const T*>(nullptr));
    else
        return std::array<game_data_note, 0>{};
}
template <class T>
constexpr bool notes_exist = []<size_t... I>(std::index_sequence<I...>) {
    for (const auto& note : notes_of<T>())
        if (!((note.member == std::string_view{reflection<T>::template variable_name<I>}) || ...))
            return false;
    return true;
}(std::make_index_sequence<reflection<T>::variable_count>{});

template <class T>
constexpr bool number = serial::integer<T> || std::is_floating_point_v<T>;
// Shown on one row with the label.
template <class T>
constexpr bool single_row = serial::boolean<T> || number<T> || serial::text<T> || std::is_enum_v<T> || serial::fixed_sequence<T> || k_reference<T>;

template <class T>
auto alternative_name() -> std::string {
    if constexpr (serial::tagged<T>)
        return label_of(serial_tag(static_cast<const T*>(nullptr)));
    else
        return std::string{serial::type_name<T>()};
}

// Full-width characters from an input method count as their ASCII forms.
template <class T>
auto number_character(char32_t codepoint) -> char32_t {
    if (codepoint >= U'\uFF01' && codepoint <= U'\uFF5E')
        codepoint -= 0xFEE0;
    if (codepoint >= U'0' && codepoint <= U'9')
        return codepoint;
    if (std::is_signed_v<T> && codepoint == U'-')
        return codepoint;
    if (std::is_floating_point_v<T> && (codepoint == U'.' || codepoint == U'e' || codepoint == U'E' || codepoint == U'+'))
        return codepoint;
    return 0;
}
auto patch_id_character(char32_t codepoint) -> char32_t {
    if (codepoint >= U'A' && codepoint <= U'Z')
        codepoint += U'a' - U'A';
    return (codepoint >= U'a' && codepoint <= U'z') || (codepoint >= U'0' && codepoint <= U'9') || codepoint == U'_' ? codepoint : 0;
}

auto id_character(char c) -> bool { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '.' || c == ':'; }

template <class T>
auto same(const T& a, const T& b) -> bool { return serial::to_json(a) == serial::to_json(b); }

template <class T>
auto enumerator_label(T value) -> std::string {
    for (const auto& item : serial::enumerators<T>)
        if (item.value == value)
            return label_of(item.name);
    return "?";
}
template <class T>
auto alternative_name_at(size_t index) -> std::string {
    std::string out;
    [&]<size_t... I>(std::index_sequence<I...>) {
        ((index == I ? (out = alternative_name<std::variant_alternative_t<I, T>>(), 0) : 0), ...);
    }(std::make_index_sequence<std::variant_size_v<T>>{});
    return out;
}
// The field path after the view's prefix ("record" or "c<column>").
auto relative(std::string_view path) -> std::string_view {
    const auto slash = path.find('/');
    return slash == std::string_view::npos ? std::string_view{} : path.substr(slash + 1);
}
auto cell_path(size_t column, std::string_view path) -> std::string { return fmt::format("c{}/{}", column, path); }
template <class T>
struct reference_record_of;
template <class Record>
struct reference_record_of<catalog_reference<Record>> {
    using type = Record;
};
template <class T>
using reference_record = typename reference_record_of<T>::type;

template <class T>
auto short_type_name() -> std::string_view {
    auto name = serial::type_name<T>();
    if (const auto colon = name.rfind("::"); colon != std::string_view::npos)
        name.remove_prefix(colon + 2);
    return name;
}
template <class T>
auto type_label() -> std::string {
    if constexpr (serial::boolean<T>)
        return "bool";
    else if constexpr (serial::integer<T>)
        return fmt::format("{}int{}", std::is_signed_v<T> ? "" : "u", 8 * sizeof(T));
    else if constexpr (std::is_floating_point_v<T>)
        return fmt::format("float{}", 8 * sizeof(T));
    else if constexpr (serial::text<T>)
        return "text";
    else if constexpr (k_reference<T>)
        return fmt::format("reference to {}", k_catalog_names[std::to_underlying(catalog_of_record<reference_record<T>>())]);
    else if constexpr (std::is_enum_v<T>)
        return fmt::format("enum {}", short_type_name<T>());
    else if constexpr (serial::fixed_sequence<T>)
        return fmt::format("{}[{}]", type_label<std::remove_cvref_t<decltype(serial::element(std::declval<T&>(), 0))>>(), serial::fixed_size<T>);
    else if constexpr (serial::optional<T>)
        return "optional " + type_label<typename T::value_type>();
    else if constexpr (serial::vector<T>)
        return "list of " + type_label<typename T::value_type>();
    else if constexpr (serial::variant<T>)
        return "variant";
    else
        return std::string{short_type_name<T>()};
}
}

auto game_data_editor::show() -> void {
    open = true;
    if (m_patches.empty())
        refresh_choices();
}

auto game_data_editor::refresh_choices() -> void {
    m_load_problem  = refresh_data_patch_choices(m_choices);
    m_wz_list_stale = true;
}

auto game_data_editor::open_patches() -> void {
    m_load_problem.clear();
    m_notice.clear();
    std::vector<data_patch> patches;
    std::vector<bool>       v_editable, v_dirty;
    try {
        for (const auto& choice : m_choices)
            if (choice.wz_load) {
                patches.push_back(choice.created ? *choice.created : read_data_patch(choice.id));
                v_editable.push_back(choice.wz_edit);
                v_dirty.push_back(choice.created.has_value());
            }
        check_load_order(patches);
    } catch (const std::exception& error) {
        m_load_problem = error.what();
        return;
    }
    m_patches    = std::move(patches);
    m_v_editable = std::move(v_editable);
    m_v_dirty    = std::move(v_dirty);
    m_selection  = {};
    m_tree_toggled.clear();
    m_toggled.clear();
    check();
    m_wz_layout_stale = true;
}

auto game_data_editor::close_patches() -> void {
    if (std::ranges::contains(m_v_dirty, true) && !confirm("close", "Unsaved edits will be lost. Click again to discard them."))
        return;
    m_patches.clear();
    m_v_editable.clear();
    m_v_dirty.clear();
    m_merged.reset();
    m_p_compiled.reset();
    m_view = m_base = {};
    m_problem.clear();
    m_notice.clear();
    m_fields.clear();
    refresh_choices();
    m_wz_layout_stale = true;
}

auto game_data_editor::create_patch() -> void {
    const auto id = to_utf8(m_new_patch.text());
    m_load_problem.clear();
    if (!valid_data_patch_id(id))
        m_load_problem = "A data patch ID needs a-z, 0-9 and _.";
    else if (std::ranges::contains(m_choices, id, &data_patch_choice::id))
        m_load_problem = fmt::format("The data patch {} already exists.", id);
    else {
        m_choices.push_back({
            .id      = id,
            .wz_load = true,
            .wz_edit = true,
            .created = data_patch{.id = id, .manifest = {.display_name = id, .dependencies = {{std::string{k_root_data_patch}, std::string{k_root_data_patch}}}}}
        });
        m_new_patch.set_text(U"");
    }
    m_wz_list_stale = true;
}

auto game_data_editor::check() -> void {
    m_p_compiled.reset();
    m_merged.reset();
    m_problem.clear();
    m_faulty_id.clear();
    m_faulty_path.clear();
    m_faulty_problem.clear();
    if (m_patches.empty())
        return;
    try {
        m_merged     = merge_data_patches(m_patches);
        m_p_compiled = std::make_shared<const compiled_game_content>(compile_game_content(*m_merged));
        return;
    } catch (const game_data_error& error) {
        m_problem        = error.what();
        m_faulty_id      = error.record;
        m_faulty_path    = error.path;
        m_faulty_problem = error.problem;
        return;
    } catch (const std::exception& error) {
        m_problem = error.what();
    }
    // The record at fault is the one the message names first.
    auto earliest = std::string::npos;
    for (const auto& patch : m_patches)
        for (const auto& entries : patch.catalogs)
            for (const auto& entry : entries) {
                const auto at  = m_problem.find(entry.id);
                const auto end = at + entry.id.size();
                if (at < earliest && (end == m_problem.size() || !id_character(m_problem[end]))) {
                    earliest    = at;
                    m_faulty_id = entry.id;
                }
            }
}

auto game_data_editor::edited(size_t patch) -> void {
    m_v_dirty[patch] = true;
    m_wz_list_stale  = true;
    m_notice.clear();
    m_pending.clear();
    check();
}

auto game_data_editor::changed(size_t column) -> void {
    if (m_selection.catalog != game_data_catalog::count && !m_selection.id.empty())
        with_catalog_record(m_selection.catalog, [&]<class Record>(std::type_identity<Record>) { commit<Record>(column); });
    edited(column == k_none ? m_selection.patch : m_v_column_patches[column]);
    // A column's edit changes what later columns inherit.
    if (column != k_none)
        m_wz_grid_stale = true;
}

auto game_data_editor::refreshed(size_t column) -> void {
    changed(column);
    m_wz_grid_stale = true;
}

auto game_data_editor::rearranged(size_t column) -> void {
    changed(column);
    m_wz_grid_stale = m_wz_fields_reset = true;
}

template <class Record>
auto game_data_editor::commit(size_t column) -> void {
    const auto patch = column == k_none ? m_selection.patch : m_v_column_patches[column];
    const auto i     = entry_index(patch, m_selection.catalog, m_selection.id);
    if (i == k_none)
        return;
    std::optional<Record> base;
    if (const auto* p_base = std::get_if<Record>(column == k_none ? &m_base : &m_v_column_bases[column]))
        base = *p_base;
    auto& entry = m_patches[patch].catalogs[std::to_underlying(m_selection.catalog)][i];
    entry       = data_patch_entry_of(base, std::get<Record>(column == k_none ? m_view : m_v_columns[column]));
    if (column == k_none)
        m_selection.id = entry.id;
}

auto game_data_editor::fault_of(std::string_view path) const -> int {
    if (m_faulty_id.empty() || m_faulty_id != m_selection.id || path.empty())
        return 0;
    if (path == m_faulty_path)
        return 2;
    return m_faulty_path.starts_with(path) && m_faulty_path.size() > path.size() && m_faulty_path[path.size()] == '/' ? 1 : 0;
}

auto game_data_editor::go_to(game_data_catalog catalog, const std::string& id) -> void {
    const auto layers = touching(catalog, id);
    if (layers.empty())
        return;
    const selection chosen{layers.back(), catalog, id};
    reveal(chosen);
    select(chosen);
}

auto game_data_editor::select(selection chosen) -> void {
    m_selection     = std::move(chosen);
    m_wz_list_stale = m_wz_grid_stale = m_wz_fields_reset = true;
    m_pending.clear();
    m_grid_view.scroll_to_top();
    m_table.scroll_to_start();
}

auto game_data_editor::reveal(const selection& chosen) -> void {
    const auto open = [&](const std::string& key, bool wz_default) {
        if (!wz_tree_open(key, wz_default) && !m_tree_toggled.erase(key))
            m_tree_toggled.insert(key);
    };
    const auto catalog = std::to_underlying(chosen.catalog);
    open(fmt::format("p/{}", chosen.patch), true);
    open(fmt::format("p/{}/{}", chosen.patch, catalog), false);
    open(fmt::format("c/{}", catalog), false);
}

auto game_data_editor::save() -> void {
    std::vector<std::string> written;
    try {
        for (size_t p = 0; p < m_patches.size(); ++p) {
            if (!m_v_editable[p] || !m_v_dirty[p])
                continue;
            write_data_patch(m_patches[p]);
            m_v_dirty[p] = false;
            written.push_back(fmt::format("{} to {}", m_patches[p].id, path_utf8(m_patches[p].directory)));
            for (auto& choice : m_choices)
                if (choice.id == m_patches[p].id)
                    choice.created.reset();
        }
        m_notice          = fmt::format("Saved {}.", fmt::join(written, ", "));
        m_wz_notice_error = false;
    } catch (const std::exception& error) {
        m_notice          = fmt::format("Saving failed: {}", error.what());
        m_wz_notice_error = true;
    }
    m_wz_list_stale = m_wz_grid_stale = true;
}

auto game_data_editor::confirm(const std::string& action, std::string_view question) -> bool {
    if (std::exchange(m_pending, {}) == action)
        return true;
    m_pending         = action;
    m_notice          = question;
    m_wz_notice_error = true;
    return false;
}

auto game_data_editor::add_dependency(size_t patch, std::string_view owner) -> void {
    auto& manifest = m_patches[patch].manifest;
    if (owner == m_patches[patch].id || depends_on(manifest, owner))
        return;
    for (size_t i = 0; i < patch; ++i)
        if (m_patches[i].id == owner) {
            add_data_patch_dependency(manifest, owner);
            m_notice          += fmt::format("{} now depends on {}. ", m_patches[patch].id, owner);
            m_wz_notice_error  = false;
            return;
        }
}

auto game_data_editor::delete_entry() -> void {
    const auto i = entry_index(m_selection.patch, m_selection.catalog, m_selection.id);
    if (i == k_none)
        return;
    auto& entries = m_patches[m_selection.patch].catalogs[std::to_underlying(m_selection.catalog)];
    entries.erase(entries.begin() + static_cast<std::ptrdiff_t>(i));
    edited(m_selection.patch);
    select({m_selection.patch, m_selection.catalog, {}});
}

auto game_data_editor::entry_index(size_t patch, game_data_catalog catalog, std::string_view id) const -> size_t {
    if (patch >= m_patches.size() || catalog == game_data_catalog::count)
        return k_none;
    const auto& entries = m_patches[patch].catalogs[std::to_underlying(catalog)];
    const auto  found   = std::ranges::find(entries, id, &data_patch_entry::id);
    return found == entries.end() ? k_none : static_cast<size_t>(found - entries.begin());
}

auto game_data_editor::touching(game_data_catalog catalog, std::string_view id) const -> std::vector<size_t> {
    std::vector<size_t> patches;
    for (size_t p = 0; p < m_patches.size(); ++p)
        if (entry_index(p, catalog, id) != k_none)
            patches.push_back(p);
    return patches;
}

auto game_data_editor::unique_editor_name(size_t patch, game_data_catalog catalog, std::string_view name) const -> std::string {
    const auto& patch_id = m_patches[patch].id;
    const auto  taken    = [&](const std::string& candidate) {
        return std::ranges::any_of(m_patches[patch].catalogs[std::to_underlying(catalog)], [&](const auto& entry) {
            return data_patch_owner(entry.id) == patch_id && serial::from_json<entry_editor_name>(entry.json).editor_name == candidate;
        });
    };
    auto unique = std::string{name};
    for (int n = 2; taken(unique); ++n)
        unique = fmt::format("{}_{}", name, n);
    return unique;
}

// The editor name, which the data patch keeps unique; the ID when the data does not merge.
auto game_data_editor::record_label(game_data_catalog catalog, std::string_view id) const -> std::string {
    if (!m_merged)
        return std::string{id};
    return with_catalog_record(catalog, [&]<class Record>(std::type_identity<Record>) {
        const auto& records = catalog_of<Record>(*m_merged);
        const auto  found   = std::ranges::find(records, id, &Record::id);
        return found == records.end() || found->editor_name.empty() ? std::string{id} : found->editor_name;
    });
}

auto game_data_editor::record_display_name(game_data_catalog catalog, std::string_view id) const -> std::string {
    if (!m_merged)
        return {};
    return with_catalog_record(catalog, [&]<class Record>(std::type_identity<Record>) {
        const auto& records = catalog_of<Record>(*m_merged);
        const auto  found   = std::ranges::find(records, id, &Record::id);
        return found == records.end() ? std::string{} : std::string{record_name(*found)};
    });
}

auto game_data_editor::invalid_fields() const -> size_t {
    return static_cast<size_t>(std::ranges::count_if(m_fields, [](const auto& entry) { return entry.second.wz_invalid; }));
}

auto game_data_editor::status() const -> std::pair<std::string, bool> {
    if (!m_load_problem.empty())
        return {m_load_problem, true};
    if (m_patches.empty())
        return {"Choose the data patches to load, then Open.", false};
    if (const auto count = invalid_fields())
        return {count == 1 ? std::string{"A field marked in red holds no valid number."} : fmt::format("{} fields marked in red hold no valid number.", count), true};
    if (!m_notice.empty())
        return {m_notice, m_wz_notice_error};
    if (!m_problem.empty())
        return {m_problem, true};
    return {std::ranges::contains(m_v_dirty, true) ? "The data checks out." : "No edits.", false};
}

auto game_data_editor::prepare(dom_tree& tree, handle_dom_node parent, glm::vec2 extent, const graphics::unifont_atlas& atlas, dom_interaction_state& interaction) -> void {
    if (m_p_tree != &tree)
        hide(interaction);
    m_p_tree  = &tree;
    m_p_atlas = &atlas;
    if (m_window.bounds.size == glm::vec2{}) {
        m_window.bounds = {
            {std::max(16.0f, (extent.x - 1100) / 2), 40            },
            {1100,           std::min(680.0f,        extent.y - 80)}
        };
        m_window.minimum = {800, 400};
    }
    if (!interaction.wz_dragging())
        m_window.cancel_drag();
    if (!tree.get(m_window.frame()))
        m_window.raise();
    if (!tree.get(m_window.frame()) || std::exchange(m_wz_layout_stale, false))
        rebuild(parent, extent, interaction);
    if (m_patches.empty()) {
        if (std::exchange(m_wz_list_stale, false))
            fill_picker();
    } else {
        if (std::exchange(m_wz_list_stale, false))
            fill_tree();
        if (std::exchange(m_wz_grid_stale, false))
            fill_grid();
    }
    for (const auto& [path, shown] : m_fields)
        if (auto* p_message = tree.get(shown.message))
            p_message->text = shown.wz_invalid ? U"Not a number" : U"";
    const auto [message, wz_error] = status();
    if (auto* p_status = tree.get(m_status)) {
        p_status->text             = to_u32string(message);
        p_status->text_style.color = wz_error ? ui_theme::k_error : ui_theme::k_text_muted;
    }
    const bool wz_testable = m_p_compiled && invalid_fields() == 0;
    const bool wz_savable  = wz_testable && std::ranges::any_of(std::views::iota(size_t{}, m_patches.size()), [&](size_t p) { return m_v_editable[p] && m_v_dirty[p]; });
    dom_button_set(tree, m_open, {.label = U"Open", .on_click = [this] { open_patches(); }});
    dom_button_set(tree, m_close, {.label = U"Data patches", .on_click = [this] { close_patches(); }});
    dom_button_set(tree, m_save, {.label = U"Save", .on_click = [this] { save(); }, .wz_enabled = wz_savable});
    dom_button_set(tree, m_test, {.label = U"Test", .on_click = [this] { m_p_test = m_p_compiled; }, .wz_enabled = wz_testable});
    m_window.layout(tree, extent);
}

auto game_data_editor::hide(dom_interaction_state& interaction) -> void {
    if (!m_p_tree || !m_p_tree->get(m_window.frame()))
        return;
    interaction.reset(*m_p_tree);
    m_p_tree->destroy(m_window.frame());
    m_window.cancel_drag();
}

auto game_data_editor::rebuild(handle_dom_node parent, glm::vec2 extent, dom_interaction_state& interaction) -> void {
    auto& tree = *m_p_tree;
    interaction.reset(tree);
    tree.destroy(m_window.frame());
    m_window.cancel_drag();
    m_window.create(tree, parent, U"Game Data Editor", std::nullopt, {.on_close = [this] { open = false; }, .wz_maximizable = true});
    const auto panel = dom_panel(tree, m_window.content(), {.flex_grow = 1});
    m_wz_detail_table.reset();
    if (m_patches.empty()) {
        m_grid_view.create(tree, panel, {.flex_grow = 1});
        m_grid                      = m_grid_view.content();
        tree.get(m_grid)->style.gap = ui_theme::k_gap;
    } else {
        m_top                                                      = dom_row(tree, panel);
        const auto body                                            = dom_row(tree, panel, {.flex_grow = 1});
        const auto left                                            = tree.create_box({.width_mode = dom_size_mode::fixed, .width = k_list_width, .gap = ui_theme::k_gap, .flex_shrink = 0}, body);
        m_filter.placeholder                                       = U"Filter";
        m_filter.on_change                                         = [this] { m_wz_list_stale = true; };
        tree.get(m_filter.create(tree, left, *m_p_atlas, {}))->key = dom_key("filter");
        m_list.create(tree, left, {.flex_grow = 1, .background_color = ui_theme::k_inset});
        m_detail = tree.create_box({.flex_grow = 1}, body);
    }
    const auto footer = dom_row(tree, panel);
    m_status          = dom_caption(tree, footer, "", ui_theme::k_text_muted);
    if (m_patches.empty())
        m_open = dom_button(tree, footer, {}, dom_fit());
    else {
        m_close = dom_button(tree, footer, {}, dom_fit());
        m_save  = dom_button(tree, footer, {}, dom_fit());
        m_test  = dom_button(tree, footer, {}, dom_fit());
    }
    m_wz_list_stale = m_wz_grid_stale = m_wz_fields_reset = true;
    m_window.layout(tree, extent);
}

auto game_data_editor::fill_picker() -> void {
    auto& tree = *m_p_tree;
    dom_clear_children(tree, m_grid);
    dom_caption(tree, m_grid, "Data patches load from top to bottom, and later ones override earlier ones. A data patch loads after the ones it depends on.", ui_theme::k_text_muted);
    add_data_patch_choice_rows(tree, m_grid, m_choices, true, [this] { m_wz_list_stale = true; });
    const auto row                                                                                                                           = dom_row(tree, m_grid);
    m_new_patch.placeholder                                                                                                                  = U"New data patch ID";
    m_new_patch.max_length                                                                                                                   = 64;
    m_new_patch.filter                                                                                                                       = patch_id_character;
    m_new_patch.on_submit                                                                                                                    = [this] { create_patch(); };
    const auto typed                                                                                                                         = m_new_patch.text();
    tree.get(m_new_patch.create(tree, row, *m_p_atlas, {.width_mode = dom_size_mode::fixed, .width = k_label_width, .flex_shrink = 0}))->key = dom_key("new_patch");
    m_new_patch.set_text(typed);
    add_button(row, "Create", false, "create", [this] { create_patch(); });
}

auto game_data_editor::wz_tree_open(const std::string& key, bool wz_default) const -> bool { return wz_default != m_tree_toggled.contains(key); }

// An arrow marks an item with children, and clicking it shows or hides them. Every record has the
// same icon, apart from the items that group records.
auto game_data_editor::tree_item(std::string_view label, std::string_view detail, const selection& target, const std::string& key, int depth, bool wz_default_open, std::optional<bool> wz_open, bool wz_record, glm::vec4 detail_color) -> void {
    auto&      tree   = *m_p_tree;
    const auto toggle = [this, key] {
        if (!m_tree_toggled.erase(key))
            m_tree_toggled.insert(key);
        m_wz_list_stale = true;
    };
    const auto item = dom_list_item(tree, m_list.content(), label, detail, m_selection == target, key, [this, target, key, wz_default_open, toggle] {
        if (m_selection == target || !wz_tree_open(key, wz_default_open))
            toggle();
        if (!(m_selection == target))
            select(target); }, detail_color, k_indent * static_cast<float>(depth));
    if (wz_record)
        tree.create_text(U"\u25A4", {.color = ui_theme::k_info}, {}, dom_leading_slot(tree, item, k_mark_width));
    const auto arrow = dom_leading_slot(tree, item, k_mark_width);
    if (wz_open)
        dom_fold_arrow(tree, arrow, *wz_open, toggle);
}

auto game_data_editor::fill_tree() -> void {
    auto& tree = *m_p_tree;
    dom_clear_children(tree, m_top);
    add_button(m_top, "By data patch", m_tree_mode == tree_mode::by_patch, "mode/patch", [this] {
        m_tree_mode     = tree_mode::by_patch;
        m_wz_list_stale = true;
    });
    add_button(m_top, "By catalog", m_tree_mode == tree_mode::by_catalog, "mode/catalog", [this] {
        m_tree_mode     = tree_mode::by_catalog;
        m_wz_list_stale = true;
    });
    dom_clear_children(tree, m_list.content());
    const auto filter  = lowercase(to_utf8(m_filter.text()));
    const auto matches = [&](game_data_catalog catalog, const std::string& id) {
        return filter.empty() || lowercase(id).contains(filter) || lowercase(record_label(catalog, id)).contains(filter) || lowercase(record_display_name(catalog, id)).contains(filter);
    };
    const auto problem = [&](const std::string& id) { return !m_faulty_id.empty() && id == m_faulty_id; };
    if (m_tree_mode == tree_mode::by_patch) {
        for (size_t p = 0; p < m_patches.size(); ++p) {
            const auto& patch   = m_patches[p];
            const auto  key     = fmt::format("p/{}", p);
            const bool  wz_open = !filter.empty() || wz_tree_open(key, true);
            tree_item(patch.id, m_v_editable[p] ? (m_v_dirty[p] ? "Edited" : "Editable") : "", {p}, key, 0, true, wz_open, false);
            if (wz_open)
                for (size_t c = 0; c < k_game_data_catalog_count; ++c) {
                    const auto  catalog = static_cast<game_data_catalog>(c);
                    const auto& entries = patch.catalogs[c];
                    const auto  shown   = std::ranges::count_if(entries, [&](const auto& entry) { return matches(catalog, entry.id); });
                    if (filter.empty() ? entries.empty() && !m_v_editable[p] : shown == 0)
                        continue;
                    const auto catalog_key     = fmt::format("{}/{}", key, c);
                    const bool wz_catalog_open = !filter.empty() || wz_tree_open(catalog_key, false);
                    tree_item(k_catalog_names[c], fmt::format("{}", entries.size()), {p, catalog}, catalog_key, 1, false, wz_catalog_open, false);
                    if (!wz_catalog_open)
                        continue;
                    for (const auto& entry : entries)
                        if (matches(catalog, entry.id)) {
                            const bool wz_override = data_patch_owner(entry.id) != patch.id;
                            tree_item(record_label(catalog, entry.id), problem(entry.id) ? "Problem" : wz_override ? "Override"
                                                                                                                   : "",
                                      {p, catalog, entry.id},
                                      fmt::format("{}/{}", catalog_key, entry.id),
                                      2,
                                      false,
                                      std::nullopt,
                                      true,
                                      problem(entry.id) ? ui_theme::k_error : ui_theme::k_text_muted);
                        }
                }
        }
        return;
    }
    for (size_t c = 0; c < k_game_data_catalog_count; ++c) {
        const auto               catalog = static_cast<game_data_catalog>(c);
        std::vector<std::string> ids;
        for (const auto& patch : m_patches)
            for (const auto& entry : patch.catalogs[c])
                if (!std::ranges::contains(ids, entry.id) && matches(catalog, entry.id))
                    ids.push_back(entry.id);
        if (!filter.empty() && ids.empty())
            continue;
        const auto catalog_key     = fmt::format("c/{}", c);
        const bool wz_catalog_open = !filter.empty() || wz_tree_open(catalog_key, false);
        tree_item(k_catalog_names[c], fmt::format("{}", ids.size()), {k_none, catalog}, catalog_key, 0, false, wz_catalog_open, false);
        if (!wz_catalog_open)
            continue;
        for (const auto& id : ids) {
            const auto layers         = touching(catalog, id);
            const auto record_key     = fmt::format("{}/{}", catalog_key, id);
            const auto detail         = problem(id) ? std::string{"Problem"} : layers.size() > 1 ? fmt::format("{} data patches", layers.size())
                                                                                                 : std::string{};
            const bool wz_record_open = wz_tree_open(record_key, false);
            tree_item(record_label(catalog, id), detail, {layers.back(), catalog, id}, record_key, 1, false, wz_record_open, true, problem(id) ? ui_theme::k_error : ui_theme::k_text_muted);
            if (!wz_record_open)
                continue;
            for (const auto p : layers) {
                const bool wz_defines = data_patch_owner(id) == m_patches[p].id;
                tree_item(m_patches[p].id, fmt::format("{}{}", wz_defines ? "Defines" : "Overrides", p == layers.back() && layers.size() > 1 ? ", wins" : ""), {p, catalog, id}, fmt::format("{}/{}", record_key, p), 2, false, std::nullopt, false);
            }
        }
    }
}

// A record's columns show in a table below its heading; anything else scrolls as a whole.
auto game_data_editor::prepare_detail(bool wz_table) -> void {
    auto& tree = *m_p_tree;
    if (m_wz_detail_table == wz_table) {
        dom_clear_children(tree, m_grid);
        if (wz_table)
            m_table.reset({}, 0);
        return;
    }
    m_wz_detail_table = wz_table;
    dom_clear_children(tree, m_detail);
    if (wz_table) {
        m_grid = tree.create_box({.padding_left = ui_theme::k_gap, .padding_bottom = ui_theme::k_gap, .gap = ui_theme::k_gap}, m_detail);
        m_table.create(tree, m_detail, {.flex_grow = 1});
        return;
    }
    m_grid_view.create(tree, m_detail, {.flex_grow = 1});
    m_grid             = m_grid_view.content();
    auto& style        = tree.get(m_grid)->style;
    style.padding_left = ui_theme::k_gap;
    style.gap          = ui_theme::k_gap;
}

auto game_data_editor::fill_grid() -> void {
    auto& tree = *m_p_tree;
    prepare_detail(m_selection.catalog != game_data_catalog::count && !m_selection.id.empty() && m_record_mode == record_mode::columns);
    if (std::exchange(m_wz_fields_reset, false))
        m_fields.clear();
    m_view = m_base = {};
    m_render_column = k_none;
    m_number_width  = k_number_width;
    if (m_selection.catalog == game_data_catalog::count && m_selection.patch < m_patches.size())
        fill_manifest();
    else if (m_selection.catalog == game_data_catalog::count)
        dom_caption(tree, m_grid, "Choose a data patch, catalog or record in the tree.", ui_theme::k_text_muted);
    else if (m_selection.id.empty())
        fill_catalog();
    else
        with_catalog_record(m_selection.catalog, [&]<class Record>(std::type_identity<Record>) { fill_record<Record>(); });
}

auto game_data_editor::fill_manifest() -> void {
    auto&      tree  = *m_p_tree;
    const auto p     = m_selection.patch;
    auto&      patch = m_patches[p];
    m_wz_editable    = m_v_editable[p];
    dom_caption(tree, m_grid, patch.id, ui_theme::k_accent);
    dom_caption(tree, m_grid, patch.directory.empty() ? std::string{"Not saved yet. Saving creates it in the first data directory."} : path_utf8(patch.directory), ui_theme::k_text_muted);
    const auto name_row = field_row(m_grid, "Display name", 0);
    add_text(name_row, "manifest/display_name", patch.manifest.display_name);
    const auto dependency_row = field_row(m_grid, "Dependencies", 0);
    if (p == 0)
        dom_caption(tree, dependency_row, "None: it is the root.", ui_theme::k_text_muted);
    for (size_t q = 0; q < p; ++q) {
        const auto& id = m_patches[q].id;
        add_button(dependency_row, id, depends_on(patch.manifest, id), fmt::format("dependency/{}", id), [this, p, id] {
            auto& manifest = m_patches[p].manifest;
            if (depends_on(manifest, id))
                remove_data_patch_dependency(manifest, id);
            else
                add_data_patch_dependency(manifest, id);
            edited(p);
            m_wz_grid_stale = true; }, m_wz_editable);
    }
    dom_caption(tree, m_grid, "A data patch references and overrides only the records of its own dependencies, which load before it.", ui_theme::k_text_muted);
    for (const auto& [alias, dependency] : patch.manifest.dependencies)
        if (alias != dependency)
            dom_caption(tree, m_grid, fmt::format("Its files name {} by the alias {}.", dependency, alias), ui_theme::k_text_muted);
    dom_caption(tree, m_grid, fmt::format("The next record it defines gets the number {}. Numbers are never reused.", patch.manifest.next_record_number), ui_theme::k_text_muted);
}

auto game_data_editor::fill_catalog() -> void {
    auto&      tree    = *m_p_tree;
    const auto catalog = m_selection.catalog;
    dom_caption(tree, m_grid, k_catalog_names[std::to_underlying(catalog)], ui_theme::k_accent);
    const auto add_new = [&](handle_dom_node row, size_t p, std::string_view label) {
        add_button(row, label, false, fmt::format("new/{}", p), [this, p, catalog] {
            with_catalog_record(catalog, [&]<class Record>(std::type_identity<Record>) { new_record<Record>(p); });
        });
    };
    if (m_selection.patch < m_patches.size()) {
        const auto p = m_selection.patch;
        dom_caption(tree, m_grid, fmt::format("{} records and overrides in {}.", m_patches[p].catalogs[std::to_underlying(catalog)].size(), m_patches[p].id), ui_theme::k_text_muted);
        if (m_v_editable[p])
            add_new(dom_row(tree, m_grid), p, "New record");
        return;
    }
    if (!std::ranges::contains(m_v_editable, true)) {
        dom_caption(tree, m_grid, "No data patch is open for editing.", ui_theme::k_text_muted);
        return;
    }
    const auto row = field_row(m_grid, "New record in", 0);
    for (size_t p = 0; p < m_patches.size(); ++p)
        if (m_v_editable[p])
            add_new(row, p, m_patches[p].id);
}

template <class Record>
auto game_data_editor::new_record(size_t patch) -> void {
    Record record{};
    record.editor_name = unique_editor_name(patch, catalog_of_record<Record>(), "new_record");
    record.id          = new_record_id(m_patches[patch]);
    auto& entries      = m_patches[patch].catalogs[std::to_underlying(catalog_of_record<Record>())];
    entries.push_back(data_patch_entry_of(std::optional<Record>{}, record));
    const selection chosen{patch, catalog_of_record<Record>(), record.id};
    edited(patch);
    reveal(chosen);
    select(chosen);
}

template <class Record>
auto game_data_editor::copy_as_new(size_t target) -> void {
    auto record        = std::get<Record>(m_view);
    record.editor_name = unique_editor_name(target, catalog_of_record<Record>(), record.editor_name);
    record.id          = new_record_id(m_patches[target]);
    record.engine_hardcoded_referenced.clear();
    edited(target);
    for_each_reference(record, [&](const std::string&, const auto& reference) { add_dependency(target, data_patch_owner(reference.id)); });
    m_patches[target].catalogs[std::to_underlying(catalog_of_record<Record>())].push_back(data_patch_entry_of(std::optional<Record>{}, record));
    check();
    const selection chosen{target, catalog_of_record<Record>(), record.id};
    reveal(chosen);
    select(chosen);
}

template <class Record>
auto game_data_editor::copy_as_override(size_t target) -> void {
    const auto id = m_selection.id;
    edited(target);
    add_dependency(target, data_patch_owner(id));
    const auto base = data_patch_base<Record>(m_patches, target, id);
    if (!base)
        return;
    m_patches[target].catalogs[std::to_underlying(catalog_of_record<Record>())].push_back(data_patch_entry_of(base, *base));
    check();
    const selection chosen{target, catalog_of_record<Record>(), id};
    reveal(chosen);
    select(chosen);
}

template <class Record>
auto game_data_editor::fill_record() -> void {
    auto&       tree    = *m_p_tree;
    const auto  p       = m_selection.patch;
    const auto  catalog = m_selection.catalog;
    const auto  id      = m_selection.id;
    const auto  i       = entry_index(p, catalog, id);
    const auto& patch   = m_patches[p];
    if (i == k_none) {
        dom_caption(tree, m_grid, fmt::format("{} has no entry {}.", patch.id, id), ui_theme::k_text_muted);
        return;
    }
    dom_caption(tree, m_grid, fmt::format("{}  {}", id, record_label(catalog, id)), ui_theme::k_accent);
    const auto mode_row = field_row(m_grid, "View", 0);
    for (const auto [mode, label] : {
             std::pair{record_mode::layer,   "Layer"  },
             {record_mode::columns, "Columns"}
    })
        add_button(mode_row, label, m_record_mode == mode, fmt::format("view/{}", label), [this, mode] {
            m_record_mode   = mode;
            m_wz_grid_stale = m_wz_fields_reset = true;
            m_open_cell.clear();
        });
    dom_caption(tree, mode_row, m_record_mode == record_mode::layer ? "One data patch's layer." : "Every data patch touching the record, in load order, with the fields and their types held in place while scrolling.", ui_theme::k_text_muted);
    if (m_record_mode == record_mode::columns) {
        fill_columns<Record>();
        return;
    }

    const auto owner = std::string{data_patch_owner(id)};
    m_wz_override    = owner != patch.id;
    m_wz_editable    = m_v_editable[p];
    m_number_width   = k_number_width;
    m_render_column  = k_none;
    try {
        const auto base = m_wz_override ? data_patch_base<Record>(m_patches, p, id) : std::nullopt;
        auto       view = base.value_or(Record{});
        serial::merge_json(patch.catalogs[std::to_underlying(catalog)][i].json, view);
        m_view = std::move(view);
        if (base)
            m_base = *base;
    } catch (const std::exception& error) {
        dom_caption(tree, m_grid, error.what(), ui_theme::k_error);
        return;
    }
    auto&         value  = std::get<Record>(m_view);
    const Record* p_base = std::get_if<Record>(&m_base);
    if (m_wz_override && !p_base)
        dom_caption(tree, m_grid, fmt::format("None of the dependencies of {} defines this record.", patch.id), ui_theme::k_error);
    add_engine_notice(value.engine_hardcoded_referenced);

    const auto layers    = touching(catalog, id);
    const auto layer_row = field_row(m_grid, "Data patches", 0);
    for (const auto q : layers)
        add_button(layer_row, m_patches[q].id, q == p, fmt::format("layer/{}", q), [this, q, catalog, id] { select({q, catalog, id}); });
    dom_caption(tree, layer_row, "The last one wins.", ui_theme::k_text_muted);

    if (std::ranges::contains(m_v_editable, true)) {
        const auto copy_row = field_row(m_grid, "Copy as new record into", 0);
        for (size_t q = 0; q < m_patches.size(); ++q)
            if (m_v_editable[q])
                add_button(copy_row, m_patches[q].id, false, fmt::format("copy/{}", q), [this, q] { copy_as_new<Record>(q); });
        // Only a data patch loading after the defining one can depend on it.
        std::vector<size_t> targets;
        for (auto q = static_cast<size_t>(std::ranges::find(m_patches, owner, &data_patch::id) - m_patches.begin()) + 1; q < m_patches.size(); ++q)
            if (m_v_editable[q] && !std::ranges::contains(layers, q))
                targets.push_back(q);
        if (!targets.empty()) {
            const auto override_row = field_row(m_grid, "Copy as override into", 0);
            for (const auto q : targets)
                add_button(override_row, m_patches[q].id, false, fmt::format("override/{}", q), [this, q] { copy_as_override<Record>(q); });
        }
    }
    if (m_wz_editable) {
        const auto label    = m_wz_override ? "Remove override" : "Delete record";
        const auto question = !m_wz_override && !value.engine_hardcoded_referenced.empty() ? fmt::format("The engine refers to this record: {} Click again to delete it anyway.", value.engine_hardcoded_referenced)
                                                                                           : fmt::format("{}: click again to confirm.", label);
        add_button(dom_row(tree, m_grid), label, false, "delete", [this, question] {
            if (confirm("delete", question))
                delete_entry(); });
    }

    const auto id_row = field_row(m_grid, "ID", 0, false, fault_of("id") != 0);
    dom_caption(tree, id_row, value.id, ui_theme::k_text);
    if (fault_of("id") == 2)
        dom_caption(tree, id_row, m_faulty_problem, ui_theme::k_error);
    const auto name_row = field_row(m_grid, "Editor name", 0, false, fault_of("editor_name") != 0);
    if (m_wz_override) {
        const auto saved = std::exchange(m_wz_editable, false);
        add_text(name_row, "record/editor_name", value.editor_name);
        m_wz_editable = saved;
    } else
        add_text(name_row, "record/editor_name", value.editor_name);
    add_note(name_row, "", m_wz_override ? "Only the definition sets it." : "Renamable: references use the ID.");
    if (fault_of("editor_name") == 2)
        dom_caption(tree, name_row, m_faulty_problem, ui_theme::k_error);
    add_members(m_grid, "record", value, p_base, 0);
}

template <class Record>
auto game_data_editor::fill_columns() -> void {
    auto&      tree    = *m_p_tree;
    const auto catalog = m_selection.catalog;
    const auto id      = m_selection.id;
    m_v_column_patches = touching(catalog, id);
    m_v_columns.clear();
    m_v_column_bases.clear();
    m_v_column_closures.clear();
    for (const auto q : m_v_column_patches) {
        try {
            const bool wz_override = data_patch_owner(id) != m_patches[q].id;
            const auto base        = wz_override ? data_patch_base<Record>(m_patches, q, id) : std::nullopt;
            auto       view        = base.value_or(Record{});
            serial::merge_json(m_patches[q].catalogs[std::to_underlying(catalog)][entry_index(q, catalog, id)].json, view);
            m_v_columns.emplace_back(std::move(view));
            m_v_column_bases.push_back(base ? record_value{*base} : record_value{});
        } catch (const std::exception& error) {
            dom_caption(tree, m_grid, fmt::format("{}: {}", m_patches[q].id, error.what()), ui_theme::k_error);
            return;
        }
        m_v_column_closures.push_back(data_patch_closure(m_patches, q));
    }
    std::vector<Record*>       values;
    std::vector<const Record*> bases;
    for (size_t c = 0; c < m_v_columns.size(); ++c) {
        values.push_back(&std::get<Record>(m_v_columns[c]));
        bases.push_back(std::get_if<Record>(&m_v_column_bases[c]));
    }
    add_engine_notice(values.front()->engine_hardcoded_referenced);
    dom_caption(tree, m_grid, "Cells a data patch sets are shaded; the value that wins is teal. Red marks values set by data patches that do not depend on each other: the later one wins without knowing of the earlier. Lists are resized and the record is copied or deleted in the layer view.", ui_theme::k_text_muted);
    std::vector<float> widths{k_label_width, k_type_width};
    widths.resize(2 + m_v_column_patches.size(), k_cell_width);
    m_table.reset(std::move(widths), 2);
    const auto header = m_table.add_header_row();
    dom_caption(tree, header[0], "Field", ui_theme::k_text);
    dom_caption(tree, header[1], "Type", ui_theme::k_text);
    for (size_t c = 0; c < m_v_column_patches.size(); ++c) {
        const auto q    = m_v_column_patches[c];
        const auto cell = header[2 + c];
        add_button(cell, m_patches[q].id, q == m_selection.patch, fmt::format("column/{}", q), [this, q, catalog, id] {
            m_record_mode = record_mode::layer;
            select({q, catalog, id});
        });
        dom_caption(tree, cell, m_v_editable[q] ? "Editable" : "", ui_theme::k_text_muted);
    }
    add_member_cells("", values, bases, 0);
    m_render_column = k_none;
}

auto game_data_editor::add_engine_notice(std::string_view text) -> void {
    const auto fault = fault_of("engine_hardcoded_referenced");
    if (text.empty() && !fault)
        return;
    const auto row = field_row(m_grid, "Engine reference", 0, false, fault != 0);
    dom_caption(*m_p_tree, row, text.empty() ? "None given." : text, ui_theme::k_accent);
    if (fault == 2)
        dom_caption(*m_p_tree, row, m_faulty_problem, ui_theme::k_error);
}

auto game_data_editor::field_row(handle_dom_node parent, std::string_view label, int depth, bool wz_changed, bool wz_fault, const std::string& fold_path, bool wz_open) -> handle_dom_node {
    auto&      tree        = *m_p_tree;
    const auto indent      = std::min(k_indent * static_cast<float>(depth), k_label_width / 2);
    const auto row         = dom_row(tree, parent, {.padding_left = indent});
    auto       label_width = k_label_width - indent;
    if (!fold_path.empty()) {
        const auto arrow = tree.create_box({.width_mode = dom_size_mode::fixed, .width = k_mark_width, .padding_top = ui_theme::k_button_padding_y, .flex_shrink = 0}, row);
        dom_fold_arrow(tree, arrow, wz_open, [this, fold_path] {
            if (!m_toggled.erase(fold_path))
                m_toggled.insert(fold_path);
            m_wz_grid_stale = true;
        });
        tree.get(arrow)->key  = dom_key(fold_path + "/toggle");
        label_width          -= k_mark_width + ui_theme::k_gap;
    }
    dom_caption(tree, row, label, wz_fault ? ui_theme::k_error : wz_changed ? ui_theme::k_accent
                                                                            : ui_theme::k_text,
                label_width);
    return row;
}

auto game_data_editor::table_row(std::string_view label, std::string_view type, int depth, int fault, const std::string& toggle_key, bool wz_open) -> std::vector<handle_dom_node> {
    auto& tree            = *m_p_tree;
    auto  cells           = m_table.add_row();
    auto& name            = tree.get(cells[0])->style;
    name.padding_left    += std::min(k_indent * static_cast<float>(depth), k_label_width / 2);
    name.stack_direction  = dom_stack_direction::column;
    name.gap              = 0;
    const auto line       = dom_row(tree, cells[0]);
    const auto arrow      = tree.create_box({.width_mode = dom_size_mode::fixed, .width = k_mark_width, .padding_top = ui_theme::k_button_padding_y, .flex_shrink = 0}, line);
    if (!toggle_key.empty()) {
        dom_fold_arrow(tree, arrow, wz_open, [this, toggle_key] {
            if (!m_toggled.erase(toggle_key))
                m_toggled.insert(toggle_key);
            m_wz_grid_stale = true;
        });
        tree.get(arrow)->key = dom_key(toggle_key + "/toggle");
    }
    dom_caption(tree, line, label, fault ? ui_theme::k_error : ui_theme::k_text);
    if (fault == 2)
        dom_caption(tree, cells[0], m_faulty_problem, ui_theme::k_error);
    dom_caption(tree, cells[1], type, ui_theme::k_text_muted);
    cells.erase(cells.begin(), cells.begin() + 2);
    return cells;
}

auto game_data_editor::begin_cell(size_t column) -> void {
    m_render_column = column;
    m_wz_editable   = m_v_editable[m_v_column_patches[column]];
    m_number_width  = k_cell_number_width;
}

auto game_data_editor::add_note(handle_dom_node row, std::string_view unit, std::string_view description) -> void {
    if (!unit.empty())
        dom_caption(*m_p_tree, row, unit, ui_theme::k_text_muted, k_unit_width);
    if (!description.empty())
        dom_caption(*m_p_tree, row, description, ui_theme::k_text_muted);
}

auto game_data_editor::add_button(handle_dom_node row, std::string_view label, bool wz_selected, const std::string& key, std::function<void()> on_click, bool wz_enabled) -> void {
    const auto node          = dom_button(*m_p_tree, row, {.label = to_u32string(label), .on_click = std::move(on_click), .wz_selected = wz_selected, .wz_enabled = wz_enabled}, dom_fit());
    m_p_tree->get(node)->key = dom_key(key);
}

auto game_data_editor::wz_expanded(const std::string& path, size_t size, int depth) const -> bool {
    return (depth <= 2 && size <= 16) != m_toggled.contains(path);
}

// Text that still reads as the value is kept, so a redraw leaves typing and the caret alone.
template <class T>
auto game_data_editor::add_text(handle_dom_node row, const std::string& path, T& value) -> void {
    auto& tree = *m_p_tree;
    if (!m_wz_editable) {
        if constexpr (serial::text<T>)
            dom_caption(tree, row, value, ui_theme::k_text);
        else
            dom_caption(tree, row, fmt::format("{}", value), ui_theme::k_text, m_number_width);
        return;
    }
    const auto column  = m_render_column;
    auto&      shown   = m_fields[path];
    auto*      p_shown = &shown;
    if constexpr (serial::text<T>) {
        shown.text.max_length = 1000;
        shown.text.on_change  = [this, p_shown, &value, column] {
            value = to_utf8(p_shown->text.text());
            changed(column);
        };
        tree.get(shown.text.create(tree, row, *m_p_atlas, {.flex_grow = 1}))->key = dom_key(path);
        if (to_utf8(shown.text.text()) != value)
            shown.text.set_text(to_u32string(value));
    } else {
        static_assert(number<T>, "the game data editor types only numbers and text");
        const auto parse = [](const std::u32string& text) -> std::optional<T> {
            const auto digits = to_utf8(text);
            const auto end    = digits.data() + digits.size();
            T          parsed{};
            const auto result = std::from_chars(digits.data(), end, parsed);
            if (digits.empty() || result.ec != std::errc{} || result.ptr != end)
                return std::nullopt;
            if constexpr (std::is_floating_point_v<T>)
                if (!std::isfinite(parsed))
                    return std::nullopt;
            return parsed;
        };
        shown.text.max_length = 32;
        shown.text.filter     = number_character<T>;
        shown.text.on_change  = [this, p_shown, &value, column, parse] {
            const auto parsed   = parse(p_shown->text.text());
            p_shown->wz_invalid = !parsed;
            if (parsed) {
                value = *parsed;
                changed(column);
            }
        };
        tree.get(shown.text.create(tree, row, *m_p_atlas, {.width_mode = dom_size_mode::fixed, .width = m_number_width, .flex_shrink = 0}))->key = dom_key(path);
        if (!shown.wz_invalid && parse(shown.text.text()) != value)
            shown.text.set_text(to_u32string(fmt::format("{}", value)));
        shown.message = tree.create_text(U"", {.color = ui_theme::k_error, .warn_fractional_glyphs = true}, {.width_mode = dom_size_mode::fit, .padding_top = ui_theme::k_button_padding_y}, row);
    }
}

template <class T>
auto game_data_editor::add_leaf(handle_dom_node row, const std::string& path, T& value) -> void {
    const auto column      = m_render_column;
    const bool wz_cell     = column != k_none;
    // In a cell, enumerations show their value until clicked, then every choice.
    const bool wz_choosing = !wz_cell || (m_open_cell == path && m_wz_editable);
    if constexpr (serial::boolean<T>)
        add_button(row, value ? "Yes" : "No", value, path, [this, &value, column] {
            value = !value;
            refreshed(column); }, m_wz_editable);
    else if constexpr (std::is_enum_v<T>) {
        if (!wz_choosing)
            add_button(row, enumerator_label(value), false, path, [this, path] {
                m_open_cell     = path;
                m_wz_grid_stale = true; }, m_wz_editable);
        else
            for (const auto& item : serial::enumerators<T>)
                add_button(row, label_of(item.name), item.value == value, fmt::format("{}/{}", path, item.name), [this, &value, column, chosen = item.value] {
                    value = chosen;
                    m_open_cell.clear();
                    refreshed(column); }, m_wz_editable);
    } else if constexpr (serial::fixed_sequence<T>)
        for (size_t i = 0; i < serial::fixed_size<T>; ++i)
            add_text(row, fmt::format("{}/{}", path, i), serial::element(value, i));
    else if constexpr (k_reference<T>) {
        const auto catalog = catalog_of_record<reference_record<T>>();
        const auto label   = value.id.empty() ? std::string{"None"} : wz_cell ? record_label(catalog, value.id)
                                                                              : fmt::format("{} ({})", record_label(catalog, value.id), value.id);
        if (m_wz_editable)
            add_button(row, label, m_open_cell == path, path + "/pick", [this, path] {
                m_open_cell     = m_open_cell == path ? std::string{} : path;
                m_wz_grid_stale = true;
                m_picker_filter.set_text(U"");
            });
        else
            dom_caption(*m_p_tree, row, label, ui_theme::k_text);
        if (!value.id.empty())
            add_button(row, "Go to", false, path + "/go_to", [this, catalog, id = value.id] { go_to(catalog, id); });
    } else
        add_text(row, path, value);
}

template <class Record>
auto game_data_editor::add_picker(handle_dom_node parent, catalog_reference<Record>& value, size_t column, float indent) -> void {
    auto&      tree                                                                                                            = *m_p_tree;
    const auto box                                                                                                             = tree.create_box({.padding_left = indent, .gap = 2, .flex_grow = 1}, parent);
    m_picker_filter.placeholder                                                                                                = U"Filter records";
    m_picker_filter.max_length                                                                                                 = 64;
    m_picker_filter.on_change                                                                                                  = [this, &value, column] { fill_picker_list(value, column); };
    tree.get(m_picker_filter.create(tree, box, *m_p_atlas, {.width_mode = dom_size_mode::fixed, .width = k_label_width}))->key = dom_key("picker/filter");
    m_picker_list                                                                                                              = tree.create_box({.gap = 2}, box);
    fill_picker_list(value, column);
}

// Below the row, starting under the column.
template <class Record>
auto game_data_editor::add_column_picker(catalog_reference<Record>& value, size_t column) -> void {
    const auto offset = m_table.column_offset(2 + column);
    add_picker(m_table.add_free_row(offset + 2 * k_cell_width).second, value, column, offset);
}

// Lists the records this data patch may refer to: its own and its dependencies'. Records of other
// data patches loading before it are offered too; choosing one adds the dependency.
template <class Record>
auto game_data_editor::fill_picker_list(catalog_reference<Record>& value, size_t column) -> void {
    auto& tree = *m_p_tree;
    dom_clear_children(tree, m_picker_list);
    const auto  patch    = column == k_none ? m_selection.patch : m_v_column_patches[column];
    const auto  catalog  = catalog_of_record<Record>();
    const auto  filter   = lowercase(to_utf8(m_picker_filter.text()));
    const auto& manifest = m_patches[patch].manifest;
    size_t      shown{}, hidden{};
    for (size_t q = 0; q <= patch; ++q) {
        const auto& owner     = m_patches[q].id;
        const bool  wz_direct = q == patch || depends_on(manifest, owner);
        for (const auto& entry : m_patches[q].catalogs[std::to_underlying(catalog)]) {
            if (data_patch_owner(entry.id) != owner)
                continue;
            const auto label        = record_label(catalog, entry.id);
            const auto display_name = record_display_name(catalog, entry.id);
            if (!filter.empty() && !lowercase(entry.id).contains(filter) && !lowercase(label).contains(filter) && !lowercase(display_name).contains(filter))
                continue;
            if (shown == k_picker_rows) {
                ++hidden;
                continue;
            }
            ++shown;
            const auto row = dom_row(tree, m_picker_list);
            add_button(row, label, entry.id == value.id, fmt::format("pick/{}", entry.id), [this, &value, column, patch, owner, wz_direct, id = entry.id] {
                if (!wz_direct)
                    add_dependency(patch, owner);
                value.id = id;
                m_open_cell.clear();
                refreshed(column);
            });
            const auto detail = display_name.empty() ? entry.id : fmt::format("{}, {}", display_name, entry.id);
            dom_caption(tree, row, wz_direct ? detail : fmt::format("{} (adds {} as a dependency)", detail, owner), ui_theme::k_text_muted);
        }
    }
    if (hidden)
        dom_caption(tree, m_picker_list, fmt::format("{} more; filter to narrow.", hidden), ui_theme::k_text_muted);
    else if (!shown)
        dom_caption(tree, m_picker_list, "No record matches.", ui_theme::k_text_muted);
}

// p_base is what an override changes: rows that differ from it are marked and can be reverted.
// Overrides keep the length of lists.
template <class T>
auto game_data_editor::add_value(handle_dom_node parent, const std::string& path, std::string_view label, std::string_view unit, std::string_view description, T& value, const T* p_base, int depth, const std::function<void(handle_dom_node)>& extra) -> void {
    const bool wz_changed = p_base && !same(*p_base, value);
    const auto fault      = fault_of(relative(path));
    const auto finish     = [&](handle_dom_node row) {
        if (wz_changed && m_wz_editable)
            add_button(row, "Revert", false, path + "/revert", [this, &value, p_base] {
                value = *p_base;
                rearranged();
            });
        if (extra)
            extra(row);
        add_note(row, unit, description);
        if (fault == 2)
            dom_caption(*m_p_tree, row, m_faulty_problem, ui_theme::k_error);
    };
    if constexpr (serial::optional<T>) {
        if (!value) {
            const auto row = field_row(parent, label, depth, wz_changed, fault != 0);
            if (m_wz_editable)
                add_button(row, "Add", false, path + "/add", [this, &value] {
                    value.emplace();
                    rearranged();
                });
            else
                dom_caption(*m_p_tree, row, "None", ui_theme::k_text_muted, k_number_width);
            finish(row);
            return;
        }
        const auto* p_inner = p_base && *p_base ? &**p_base : nullptr;
        add_value(parent, path, label, unit, description, *value, p_inner, depth, [&](handle_dom_node row) {
            if (m_wz_editable)
                add_button(row, "Remove", false, path + "/remove", [this, &value] {
                    value.reset();
                    rearranged();
                });
            if (wz_changed && !p_inner && m_wz_editable)
                add_button(row, "Revert", false, path + "/revert", [this, &value, p_base] {
                    value = *p_base;
                    rearranged();
                });
            if (extra)
                extra(row);
        });
    } else if constexpr (single_row<T>) {
        const auto row = field_row(parent, label, depth, wz_changed, fault != 0);
        add_leaf(row, path, value);
        finish(row);
        if constexpr (k_reference<T>)
            if (m_open_cell == path && m_wz_editable)
                add_picker(parent, value, k_none, k_label_width);
    } else if constexpr (serial::vector<T>) {
        const bool wz_open      = wz_expanded(path, value.size(), depth);
        const bool wz_resizable = m_wz_editable && !m_wz_override;
        const auto row          = field_row(parent, fmt::format("{} ({})", label, value.size()), depth, wz_changed, fault != 0, value.empty() ? std::string{} : path, wz_open);
        if (wz_resizable)
            add_button(row, "Add", false, path + "/add", [this, &value, path, depth] {
                value.emplace_back();
                if (!wz_expanded(path, value.size(), depth) && !m_toggled.erase(path))
                    m_toggled.insert(path);
                rearranged();
            });
        finish(row);
        if (wz_open)
            for (size_t i = 0; i < value.size(); ++i) {
                const auto* p_item = p_base && i < p_base->size() ? &(*p_base)[i] : nullptr;
                add_value(parent, fmt::format("{}/{}", path, i), fmt::format("#{}", i + 1), "", "", value[i], p_item, depth + 1, [&](handle_dom_node item_row) {
                    if (wz_resizable)
                        add_button(item_row, "Remove", false, fmt::format("{}/{}/remove", path, i), [this, &value, i] {
                            value.erase(value.begin() + static_cast<std::ptrdiff_t>(i));
                            rearranged();
                        });
                });
            }
    } else if constexpr (serial::variant<T>) {
        const auto row = field_row(parent, label, depth, wz_changed, fault != 0);
        [&]<size_t... I>(std::index_sequence<I...>) {
            (add_button(row, alternative_name<std::variant_alternative_t<I, T>>(), value.index() == I, fmt::format("{}/type/{}", path, I), [this, &value] {
                 if (value.index() == I)
                     return;
                 value.template emplace<I>();
                 rearranged(); }, m_wz_editable), ...);
        }(std::make_index_sequence<std::variant_size_v<T>>{});
        finish(row);
        std::visit([&](auto& alternative) {
            using A             = std::remove_cvref_t<decltype(alternative)>;
            const A* p_matching = p_base ? std::get_if<A>(p_base) : nullptr;
            add_members(parent, path, alternative, p_matching, depth + 1);
        },
                   value);
    } else if constexpr (serial::object<T>) {
        const auto row = field_row(parent, label, depth, wz_changed, fault != 0);
        finish(row);
        add_members(parent, path, value, p_base, depth + 1);
    } else
        static_assert(serial::unsupported<T>, "the game data editor shows no such type");
}

template <class T>
auto game_data_editor::add_members(handle_dom_node parent, const std::string& path, T& value, const T* p_base, int depth) -> void {
    static_assert(notes_exist<T>, "game_data_notes names a member that does not exist");
    const auto one = [&](std::string_view name, auto& member, const auto* p_member) {
        if (depth == 0 && (name == "id" || name == "editor_name" || name == "engine_hardcoded_referenced"))
            return;
        game_data_note note{name};
        for (const auto& candidate : notes_of<T>())
            if (candidate.member == name)
                note = candidate;
        add_value(parent, fmt::format("{}/{}", path, name), label_of(name), note.unit, note.description, member, p_member, depth, {});
    };
    if (p_base)
        serial::for_each_member_pair(value, *p_base, [&](std::string_view name, auto& member, const auto& base_member) { one(name, member, &base_member); });
    else
        serial::for_each_member(value, [&](std::string_view name, auto& member) { one(name, member, static_cast<const std::remove_cvref_t<decltype(member)>*>(nullptr)); });
}

template <class T>
auto game_data_editor::cell_backgrounds(const std::vector<T*>& values, const std::vector<const T*>& bases) const -> std::vector<glm::vec4> {
    std::vector<glm::vec4> out(values.size());
    std::vector<bool>      v_set(values.size());
    size_t                 winner{k_none}, previous{k_none};
    for (size_t c = 0; c < values.size(); ++c) {
        v_set[c] = values[c] && (!bases[c] || !same(*bases[c], *values[c]));
        if (!v_set[c])
            continue;
        out[c] = k_overridden_color;
        winner = c;
    }
    if (winner != k_none)
        out[winner] = k_wins_color;
    for (size_t c = 0; c < values.size(); ++c) {
        if (!v_set[c])
            continue;
        if (previous != k_none && !m_v_column_closures[c][m_v_column_patches[previous]])
            out[previous] = out[c] = k_conflict_color;
        previous = c;
    }
    return out;
}

template <class T>
auto game_data_editor::add_cells(const std::string& path, std::string_view label, std::string_view unit, const std::vector<T*>& values, const std::vector<const T*>& bases, int depth) -> void {
    auto&      tree  = *m_p_tree;
    const auto count = values.size();
    const auto fault = fault_of(path);
    const auto type  = unit.empty() ? type_label<T>() : fmt::format("{} ({})", type_label<T>(), unit);
    const auto paint = [&](const std::vector<handle_dom_node>& cells) {
        const auto backgrounds = cell_backgrounds(values, bases);
        for (size_t c = 0; c < count; ++c)
            if (backgrounds[c].a > 0)
                tree.get(cells[c])->style.background_color = backgrounds[c];
    };
    if constexpr (serial::optional<T>) {
        using U = typename T::value_type;
        std::vector<U*>       inner(count);
        std::vector<const U*> inner_bases(count);
        for (size_t c = 0; c < count; ++c) {
            inner[c]       = values[c] && *values[c] ? &**values[c] : nullptr;
            inner_bases[c] = bases[c] && *bases[c] ? &**bases[c] : nullptr;
        }
        const auto cells = table_row(label, type, depth, fault);
        paint(cells);
        for (size_t c = 0; c < count; ++c) {
            if (!values[c]) {
                dom_caption(tree, cells[c], "-", ui_theme::k_text_muted);
                continue;
            }
            begin_cell(c);
            auto& value = *values[c];
            if (!value) {
                if (m_wz_editable)
                    add_button(cells[c], "Add", false, cell_path(c, path) + "/add", [this, &value, c] {
                        value.emplace();
                        rearranged(c);
                    });
                else
                    dom_caption(tree, cells[c], "None", ui_theme::k_text_muted);
                continue;
            }
            if constexpr (single_row<U>)
                add_leaf(cells[c], cell_path(c, path), *value);
            if (m_wz_editable)
                add_button(cells[c], "Remove", false, cell_path(c, path) + "/remove", [this, &value, c] {
                    value.reset();
                    rearranged(c);
                });
        }
        m_render_column = k_none;
        if constexpr (k_reference<U>)
            for (size_t c = 0; c < count; ++c)
                if (inner[c] && m_open_cell == cell_path(c, path) && m_v_editable[m_v_column_patches[c]])
                    add_column_picker(*inner[c], c);
        if constexpr (serial::object<U> && !single_row<U>)
            add_member_cells(path, inner, inner_bases, depth + 1);
        else if constexpr (!single_row<U>)
            add_cells(path, "Value", "", inner, inner_bases, depth + 1);
    } else if constexpr (single_row<T>) {
        const auto cells = table_row(label, type, depth, fault);
        paint(cells);
        for (size_t c = 0; c < count; ++c) {
            if (!values[c]) {
                dom_caption(tree, cells[c], "-", ui_theme::k_text_muted);
                continue;
            }
            begin_cell(c);
            add_leaf(cells[c], cell_path(c, path), *values[c]);
        }
        m_render_column = k_none;
        if constexpr (k_reference<T>)
            for (size_t c = 0; c < count; ++c)
                if (values[c] && m_open_cell == cell_path(c, path) && m_v_editable[m_v_column_patches[c]])
                    add_column_picker(*values[c], c);
    } else if constexpr (serial::vector<T>) {
        using U = typename T::value_type;
        size_t longest{};
        for (const auto* p_value : values)
            if (p_value)
                longest = std::max(longest, p_value->size());
        const auto toggle_key = "columns/" + path;
        const bool wz_open    = wz_expanded(toggle_key, longest, depth);
        const auto cells      = table_row(label, type, depth, fault, longest ? toggle_key : std::string{}, wz_open);
        paint(cells);
        for (size_t c = 0; c < count; ++c)
            dom_caption(tree, cells[c], values[c] ? fmt::format("{} entries", values[c]->size()) : std::string{"-"}, ui_theme::k_text_muted);
        if (wz_open)
            for (size_t i = 0; i < longest; ++i) {
                std::vector<U*>       items(count);
                std::vector<const U*> item_bases(count);
                for (size_t c = 0; c < count; ++c) {
                    items[c]      = values[c] && i < values[c]->size() ? &(*values[c])[i] : nullptr;
                    item_bases[c] = bases[c] && i < bases[c]->size() ? &(*bases[c])[i] : nullptr;
                }
                add_cells(fmt::format("{}/{}", path, i), fmt::format("#{}", i + 1), "", items, item_bases, depth + 1);
            }
    } else if constexpr (serial::variant<T>) {
        const auto cells = table_row(label, type, depth, fault);
        paint(cells);
        for (size_t c = 0; c < count; ++c) {
            if (!values[c]) {
                dom_caption(tree, cells[c], "-", ui_theme::k_text_muted);
                continue;
            }
            begin_cell(c);
            auto&      value       = *values[c];
            const auto key         = cell_path(c, path);
            const bool wz_choosing = m_open_cell == key && m_wz_editable;
            if (!wz_choosing)
                add_button(cells[c], alternative_name_at<T>(value.index()), false, key + "/type", [this, key] {
                    m_open_cell     = key;
                    m_wz_grid_stale = true; }, m_wz_editable);
            else
                [&]<size_t... I>(std::index_sequence<I...>) {
                    (add_button(cells[c], alternative_name<std::variant_alternative_t<I, T>>(), value.index() == I, fmt::format("{}/type/{}", key, I), [this, &value, c] {
                        m_open_cell.clear();
                        if (value.index() == I) {
                            m_wz_grid_stale = true;
                            return;
                        }
                        value.template emplace<I>();
                        rearranged(c); }), ...);
                }(std::make_index_sequence<std::variant_size_v<T>>{});
        }
        m_render_column = k_none;
        std::vector<size_t> kinds;
        for (const auto* p_value : values)
            if (p_value && !std::ranges::contains(kinds, p_value->index()))
                kinds.push_back(p_value->index());
        [&]<size_t... I>(std::index_sequence<I...>) {
            const auto one = [&]<size_t N>() {
                using A = std::variant_alternative_t<N, T>;
                if (!std::ranges::contains(kinds, N))
                    return;
                std::vector<A*>       alternatives(count);
                std::vector<const A*> alternative_bases(count);
                for (size_t c = 0; c < count; ++c) {
                    alternatives[c]      = values[c] ? std::get_if<A>(values[c]) : nullptr;
                    alternative_bases[c] = bases[c] ? std::get_if<A>(bases[c]) : nullptr;
                }
                if (kinds.size() > 1)
                    table_row(alternative_name<A>(), type_label<A>(), depth + 1, 0);
                if constexpr (serial::object<A> && !single_row<A>)
                    add_member_cells(path, alternatives, alternative_bases, depth + 1);
                else
                    add_cells(path, alternative_name<A>(), "", alternatives, alternative_bases, depth + 1);
            };
            (one.template operator()<I>(), ...);
        }(std::make_index_sequence<std::variant_size_v<T>>{});
    } else if constexpr (serial::object<T>) {
        table_row(label, type, depth, fault);
        add_member_cells(path, values, bases, depth + 1);
    } else
        static_assert(serial::unsupported<T>, "the game data editor shows no such type");
}

template <class T>
auto game_data_editor::add_member_cells(const std::string& path, const std::vector<T*>& values, const std::vector<const T*>& bases, int depth) -> void {
    static_assert(notes_exist<T>, "game_data_notes names a member that does not exist");
    [&]<size_t... I>(std::index_sequence<I...>) {
        const auto one = [&]<size_t N>() {
            if constexpr (serial::included<T, N>) {
                const std::string_view name{reflection<T>::template variable_name<N>};
                if (depth == 0 && (name == "id" || name == "editor_name" || name == "engine_hardcoded_referenced"))
                    return;
                using M = std::remove_cvref_t<decltype(reflection<T>::template ref<N>(std::declval<T&>()))>;
                std::vector<M*>       members(values.size());
                std::vector<const M*> member_bases(values.size());
                for (size_t c = 0; c < values.size(); ++c) {
                    members[c]      = values[c] ? &reflection<T>::template ref<N>(*values[c]) : nullptr;
                    member_bases[c] = bases[c] ? &reflection<T>::template ref<N>(*bases[c]) : nullptr;
                }
                game_data_note note{name};
                for (const auto& candidate : notes_of<T>())
                    if (candidate.member == name)
                        note = candidate;
                add_cells(path.empty() ? std::string{name} : fmt::format("{}/{}", path, name), label_of(name), note.unit, members, member_bases, depth);
            }
        };
        (one.template operator()<I>(), ...);
    }(std::make_index_sequence<reflection<T>::variable_count>{});
}
