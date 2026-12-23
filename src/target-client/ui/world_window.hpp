#pragma once

#include "network/session.hpp"
#include "ui/data_patch_choices.hpp"
#include "ui/dom_interaction.hpp"
#include "ui/dom_scroll_view.hpp"
#include "ui/dom_text_field.hpp"
#include "ui/floating_window.hpp"

// New World and Load World. Both show every world option: those fixed when a world is created can
// be chosen for a new world and are read-only for a saved one; the rest can change before loading.
class world_window {
public:
    static constexpr size_t k_engine_field_count = 9;
    enum class page : uint8_t { create,
                                load };
    struct request {
        std::filesystem::path                        directory; // Empty for a new world.
        world_options                                options;
        std::shared_ptr<const compiled_game_content> content;   // A new world's compiled data patches.
    };
    bool open{};

    // Opens the page; Load World lists the worlds under saves again.
    auto show(page value, const std::filesystem::path& saves) -> void;
    auto prepare(dom_tree& tree, handle_dom_node parent, glm::vec2 extent, const graphics::unifont_atlas& atlas, dom_interaction_state& interaction) -> void;
    auto hide(dom_interaction_state& interaction) -> void;
    auto window() const -> const floating_window& { return m_window; }
    auto take_request() -> std::optional<request> { return std::exchange(m_request, std::nullopt); }
    // Shown in the footer, for a request that failed.
    auto set_problem(std::string text) -> void { m_problem = std::move(text); }

private:
    struct saved_world {
        std::filesystem::path directory;
        std::string           created;
        net::world_summary    summary;

        auto label() const -> std::string { return summary.options && !summary.options->name.empty() ? summary.options->name : created; }
    };

    auto rebuild(handle_dom_node parent, glm::vec2 extent, dom_interaction_state& interaction) -> void;
    auto fill() -> void;
    auto add_options(handle_dom_node parent, bool wz_fixed_editable) -> void;
    auto select(size_t index) -> void;
    auto confirm() -> void;
    auto seed_problem() const -> std::string_view;
    // Of the typed rules and engine settings.
    auto typed_options_problem() const -> std::string_view;
    // Compiles the chosen data patches for a new world.
    auto check_data_patches() -> void;

    dom_tree*                                        m_p_tree{};
    const graphics::unifont_atlas*                   m_p_atlas{};
    dom_text_field                                   m_name, m_seed;
    std::array<dom_text_field, k_engine_field_count> m_engine_fields;
    std::array<bool, k_engine_field_count>           m_engine_field_invalid{};
    dom_text_field                                   m_character_limit;
    bool                                             m_wz_character_limit_invalid{};
    floating_window                                  m_window;
    dom_scroll_view                                  m_list, m_detail_view;
    page                                             m_page{};
    page                                             m_built{};
    world_options                                    m_options;
    std::vector<saved_world>                         m_v_saved;
    size_t                                           m_selected{};
    std::optional<request>                           m_request;
    std::string                                      m_problem;
    std::vector<data_patch_choice>                   m_v_data_patch_choices; // Kept between visits.
    std::shared_ptr<const compiled_game_content>     m_p_content;
    std::string                                      m_data_problem;
    bool                                             m_wz_stale{};
    handle_dom_node                                  m_detail, m_status, m_confirm;
};
