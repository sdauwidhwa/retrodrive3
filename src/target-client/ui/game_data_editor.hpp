#pragma once

#include "gameplay/data_patch.hpp"
#include "ui/data_patch_choices.hpp"
#include "ui/dom_interaction.hpp"
#include "ui/dom_scroll_view.hpp"
#include "ui/dom_table.hpp"
#include "ui/dom_text_field.hpp"
#include <map>
#include <set>

// The game data editor (docs/game_data.md#editor). It first asks which data patches to load, in
// load order, and which of them to edit. Then it shows their records in a tree, and the fields of a
// record built from the record type: one data patch's layer, or every layer side by side in a
// table. Every edit merges and compiles the data patches again. Edits stay in memory until saved,
// across leaving the editor and testing them in a game.
class game_data_editor {
public:
    auto show() -> void;
    auto prepare(dom_tree& tree, handle_dom_node parent, const graphics::unifont_atlas& atlas, dom_interaction_state& interaction) -> void;
    auto hide(dom_interaction_state& interaction) -> void;
    auto wz_patches_open() const noexcept -> bool { return !m_patches.empty(); }
    // The compiled data, once Test is clicked.
    auto take_test() -> std::shared_ptr<const compiled_game_content> { return std::exchange(m_p_test, nullptr); }
    // Menu was clicked: back to the menu, the data patches staying open.
    auto take_leave() -> bool { return std::exchange(m_wz_leave_requested, false); }
    // Shown in the footer, for a test that failed to start.
    auto set_problem(std::string text) -> void {
        m_notice          = std::move(text);
        m_wz_notice_error = true;
    }

private:
    static constexpr size_t k_none = SIZE_MAX;

    struct field {
        dom_text_field  text;
        handle_dom_node message;
        bool            wz_invalid{};
    };
    enum class tree_mode : uint8_t { by_patch,
                                     by_catalog };
    enum class record_mode : uint8_t { layer,
                                       columns };
    // A data patch alone shows its manifest, a catalog its records, and a record ID that data
    // patch's layer of the record.
    struct selection {
        size_t            patch{k_none};
        game_data_catalog catalog{game_data_catalog::count};
        std::string       id;
        auto              operator==(const selection&) const -> bool = default;
    };
    // Alternatives follow game_data_catalog.
    using record_value = std::variant<std::monostate, structure_part_definition, connection_kind_definition, item_definition, actor_definition, deposit_resource_definition, biome_definition, tree_species_definition, character_action_state_definition, seat_kind_definition, crafting_environment_definition, recipe_definition, mixture_component_definition, alloy_definition>;

    auto refresh_choices() -> void;
    auto open_patches() -> void;
    auto close_patches() -> void;
    auto create_patch() -> void;
    auto check() -> void;
    auto edited(size_t patch) -> void;
    // An edit of the shown layer (k_none) or of a column; refreshed also redraws the fields, and
    // rearranged also forgets typed text, for edits that change which fields exist.
    auto changed(size_t column = k_none) -> void;
    auto refreshed(size_t column = k_none) -> void;
    auto rearranged(size_t column = k_none) -> void;
    auto select(selection chosen) -> void;
    auto reveal(const selection& chosen) -> void;
    auto save() -> void;
    auto confirm(const std::string& action, std::string_view question) -> bool;
    auto add_dependency(size_t patch, std::string_view owner) -> void;
    auto delete_entry() -> void;
    auto entry_index(size_t patch, game_data_catalog catalog, std::string_view id) const -> size_t;
    auto touching(game_data_catalog catalog, std::string_view id) const -> std::vector<size_t>;
    auto unique_editor_name(size_t patch, game_data_catalog catalog, std::string_view name) const -> std::string;
    auto record_label(game_data_catalog catalog, std::string_view id) const -> std::string;
    auto record_display_name(game_data_catalog catalog, std::string_view id) const -> std::string;
    auto invalid_fields() const -> size_t;
    auto status() const -> std::pair<std::string, bool>;
    template <class Record>
    auto commit(size_t column) -> void;
    // 2 at the member at fault, 1 within it, otherwise 0; path is relative to the record.
    auto fault_of(std::string_view path) const -> int;
    auto go_to(game_data_catalog catalog, const std::string& id) -> void;
    template <class Record>
    auto new_record(size_t patch) -> void;
    template <class Record>
    auto copy_as_new(size_t target) -> void;
    template <class Record>
    auto copy_as_override(size_t target) -> void;

    auto rebuild(handle_dom_node parent, dom_interaction_state& interaction) -> void;
    auto fill_picker() -> void;
    auto fill_tree() -> void;
    auto prepare_detail(bool wz_table) -> void;
    auto fill_grid() -> void;
    auto fill_manifest() -> void;
    auto fill_catalog() -> void;
    template <class Record>
    auto fill_record() -> void;
    template <class Record>
    auto fill_columns() -> void;
    auto wz_tree_open(const std::string& key, bool wz_default) const -> bool;
    // wz_open is unset for an item without children.
    auto tree_item(std::string_view label, std::string_view detail, const selection& target, const std::string& key, int depth, bool wz_default_open, std::optional<bool> wz_open, bool wz_record, glm::vec4 detail_color = ui_theme::k_text_muted) -> void;

    // A fold path puts an arrow before the label that shows or hides what the path holds.
    auto field_row(handle_dom_node parent, std::string_view label, int depth, bool wz_changed = false, bool wz_fault = false, const std::string& fold_path = {}, bool wz_open = false) -> handle_dom_node;
    auto add_engine_notice(std::string_view text) -> void;
    auto add_note(handle_dom_node row, std::string_view unit, std::string_view description) -> void;
    auto add_button(handle_dom_node row, std::string_view label, bool wz_selected, const std::string& key, std::function<void()> on_click, bool wz_enabled = true) -> void;
    auto wz_expanded(const std::string& path, size_t size, int depth) const -> bool;
    template <class T>
    auto add_text(handle_dom_node row, const std::string& path, T& value) -> void;
    // A value shown on one row: in the layer view, or in a column cell while m_render_column is set.
    template <class T>
    auto add_leaf(handle_dom_node row, const std::string& path, T& value) -> void;
    template <class Record>
    auto add_picker(handle_dom_node parent, catalog_reference<Record>& value, size_t column, float indent) -> void;
    template <class Record>
    auto add_column_picker(catalog_reference<Record>& value, size_t column) -> void;
    template <class Record>
    auto fill_picker_list(catalog_reference<Record>& value, size_t column) -> void;
    template <class T>
    auto add_value(handle_dom_node parent, const std::string& path, std::string_view label, std::string_view unit, std::string_view description, T& value, const T* p_base, int depth, const std::function<void(handle_dom_node)>& extra) -> void;
    template <class T>
    auto add_members(handle_dom_node parent, const std::string& path, T& value, const T* p_base, int depth) -> void;
    // One table row per field across the columns; a column without the field has a null value.
    template <class T>
    auto add_cells(const std::string& path, std::string_view label, std::string_view unit, const std::vector<T*>& values, const std::vector<const T*>& bases, int depth) -> void;
    template <class T>
    auto add_member_cells(const std::string& path, const std::vector<T*>& values, const std::vector<const T*>& bases, int depth) -> void;
    // The field's name and type cells, filled; returns a cell per column. A toggle key gives the
    // name an arrow that shows or hides what is below.
    auto table_row(std::string_view label, std::string_view type, int depth, int fault, const std::string& toggle_key = {}, bool wz_open = false) -> std::vector<handle_dom_node>;
    template <class T>
    auto cell_backgrounds(const std::vector<T*>& values, const std::vector<const T*>& bases) const -> std::vector<glm::vec4>;
    auto begin_cell(size_t column) -> void;

    dom_tree*                                    m_p_tree{};
    const graphics::unifont_atlas*               m_p_atlas{};
    dom_scroll_view                              m_list, m_grid_view;
    dom_table                                    m_table;
    dom_text_field                               m_filter, m_new_patch, m_picker_filter;
    // m_grid holds the shown fields, or the heading above the table.
    handle_dom_node                              m_root, m_top, m_detail, m_grid, m_status, m_open, m_leave, m_close, m_save, m_test, m_picker_list;
    std::optional<bool>                          m_wz_detail_table; // How m_detail is built, if it is.
    std::vector<data_patch_choice>               m_choices;
    std::vector<data_patch>                      m_patches;         // In load order; empty while choosing them.
    std::vector<bool>                            m_v_editable, m_v_dirty;
    std::optional<compiled_game_content>         m_merged;
    std::shared_ptr<const compiled_game_content> m_p_compiled, m_p_test;
    bool                                         m_wz_leave_requested{};
    // The shown record layer, and what it overrides.
    record_value                                 m_view, m_base;
    bool                                         m_wz_editable{}, m_wz_override{};
    selection                                    m_selection;
    tree_mode                                    m_tree_mode{};
    record_mode                                  m_record_mode{};
    // The columns of the record: patches touching it in load order, each with its layer and base.
    std::vector<size_t>                          m_v_column_patches;
    std::vector<record_value>                    m_v_columns, m_v_column_bases;
    std::vector<std::vector<bool>>               m_v_column_closures;
    size_t                                       m_render_column{k_none};
    float                                        m_number_width{};
    std::string                                  m_open_cell; // A field path showing its choices or record picker.
    std::map<std::string, field>                 m_fields;    // By path; they keep typed text across rebuilds.
    std::set<std::string>                        m_toggled, m_tree_toggled;
    std::string                                  m_load_problem, m_problem, m_faulty_id, m_faulty_path, m_faulty_problem, m_notice, m_pending;
    bool                                         m_wz_notice_error{}, m_wz_layout_stale{}, m_wz_list_stale{}, m_wz_grid_stale{}, m_wz_fields_reset{};
};
