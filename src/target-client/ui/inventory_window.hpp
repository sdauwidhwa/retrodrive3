#pragma once

#include "gameplay/game_commands.hpp"
#include "gameplay/world_engine_settings.hpp"
#include "ui/dom_interaction.hpp"
#include "ui/dom_scroll_view.hpp"
#include "ui/floating_window.hpp"
#include "ui/inspector_content.hpp"
#include <deque>

// Containers within the character's reach on the left, the selected inventory's content on the
// right. Stacks are dragged onto any inventory in either pane, or out of every window to drop them;
// holding the split action drags half.
// Crafting, below the containers, lists the recipes instead (docs/crafting.md).
// A crafting machine's inventories also list its recipes.
// Batches of one kind, differing in what they are made of, fold into one row.
// Rebuilds when an inventory revision, a machine's recipe, the containers in reach or the selection change.
class inventory_window {
public:
    bool                         open{};
    std::optional<container_ref> reveal;   // Selected on the next prepare.
    std::vector<game_command>    requests; // Taken by the host.

    auto prepare(dom_tree& tree, handle_dom_node parent, const vessel_snapshot& snapshot, const world_engine_settings& engine, player_id player, std::string_view status, bool wz_split, inspector_shared_state& inspector_shared, glm::vec2 extent, glm::vec2 pointer, dom_interaction_state& interaction) -> void;
    // Removes the window from the tree while closed.
    auto hide(dom_tree& tree, dom_interaction_state& interaction) -> void;
    auto window() const -> const floating_window& { return m_window; }

private:
    struct listed_inventory {
        inventory_address           address;
        const inventory_instance*   p_inventory{};
        const inventory_definition* p_definition{};
        std::string                 path;
        bool                        wz_packed{};
    };
    struct drop_target {
        handle_dom_node   node;
        inventory_address address;
    };
    struct dragged_stack {
        inventory_address source;
        uint32_t          stack{};
        item_kind         kind{};
        uint32_t          count{};
        item_id           id{};
        std::u32string    label;
        glm::vec2         start{};
        bool              wz_moved{};
        bool              wz_kind{}; // Every plain stack of the kind in the source; stack is then unused.
    };

    auto rebuild(handle_dom_node parent, glm::vec2 extent, dom_interaction_state& interaction) -> void;
    auto list_container(std::string label, container_ref ref, std::span<const inventory_definition> definitions, const std::vector<inventory_instance>& inventories, const item_stack* p_owner, bool wz_counted, size_t depth, const std::string& path, const std::optional<dragged_stack>& dragged, const std::string& slot = {}) -> void;
    auto add_tree_row(std::u32string label, size_t depth, std::optional<inventory_address> address, const std::optional<dragged_stack>& dragged) -> void;
    auto make_draggable(handle_dom_node node, dragged_stack dragged) -> void;
    auto fill_content(handle_dom_node pane, const listed_inventory& shown) -> void;
    auto fill_recipes(handle_dom_node pane, const character_walker_state& walker) -> void;
    // The machine's recipes, below what the shown inventory holds, when it is a crafting machine's.
    auto fill_machine(const inventory_address& shown) -> void;
    auto machine_status(const vessel_snapshot& snapshot) const -> std::string;
    auto drop(glm::vec2 point) -> void;
    // The stacks a drag takes and how many of each, last stack first, so that the earlier ones keep their place.
    auto dragged_stacks() const -> std::vector<std::pair<uint32_t, uint32_t>>;

    dom_tree*                                       m_p_tree{};
    handle_dom_node                                 m_parent; // Releasing a drag over it drops into the world.
    floating_window                                 m_window;
    dom_scroll_view                                 m_tree_view, m_content_view;
    handle_dom_node                                 m_ghost, m_status_text, m_split_text, m_machine_text;
    std::shared_ptr<const vessel_snapshot>          m_p_snapshot;
    inspector_shared_state*                         m_p_inspector_shared{};
    character_walker_id                             m_walker{};
    std::vector<std::pair<container_ref, uint32_t>> m_signature;
    std::vector<std::optional<recipe_kind>>         m_recipe_signature; // Chosen on the crafting machines in reach.
    std::array<std::optional<held_item>, 2>         m_held_signature;
    std::vector<listed_inventory>                   m_v_listed;
    std::deque<std::vector<inventory_instance>>     m_v_empty_parts; // Listed for storage parts that hold nothing.
    std::vector<drop_target>                        m_v_targets;
    std::optional<inventory_address>                m_selected;
    bool                                            m_wz_recipes_shown{};
    std::optional<inventory_address>                m_content_shown; // What m_content_view was last built for; none for the recipes.
    std::optional<dragged_stack>                    m_drag;
    std::vector<item_kind>                          m_v_unfolded;    // Kinds whose batches are listed one by one.
    std::string                                     m_status;
    uint64_t                                        m_tick{};
    world_engine_settings                           m_engine;
    bool                                            m_wz_split{};
    bool                                            m_wz_dirty{true};
};
