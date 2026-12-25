#pragma once

#include "ui/game_data_editor.hpp"
#include "ui/multiplayer_menu_page.hpp"
#include "ui/settings_menu_page.hpp"
#include "ui/world_menu_page.hpp"

// The full-screen menu: the main menu, and in game the menu the menu key opens. Navigation on the
// left, the chosen page on the right. Settings replaces the navigation with its sections, and the
// game data editor fills the screen once its data patches are open.
class menu_screen {
public:
    enum class page : uint8_t { none,
                                new_world,
                                load_world,
                                multiplayer,
                                game_data_editor,
                                settings };
    enum class request : uint8_t { save,
                                   leave,
                                   quit };
    // What the menu offers in game.
    struct in_game {
        bool wz_savable{};
        bool wz_pausable{}; // Only a local world can pause.
    };
    struct context {
        const graphics::unifont_atlas*     p_atlas{};
        const input::keymap*               p_keymap{};
        const graphics::graphics_settings* p_graphics_settings{};
        input::controls*                   p_controls{};
        std::filesystem::path              saves, config;
        std::optional<in_game>             game; // Absent in the main menu.
    };

    // In game only; the main menu is always open.
    bool                  open{};
    bool                  wz_pause_while_open{};
    std::string           notice; // Under the navigation, such as the result of saving.
    world_menu_page       worlds;
    multiplayer_menu_page multiplayer;
    settings_menu_page    settings;
    game_data_editor      data_editor;

    auto show(page value, const context& context) -> void;
    auto shown() const noexcept -> page { return m_page; }
    auto prepare(dom_tree& tree, handle_dom_node parent, glm::vec2 extent, const context& context, dom_interaction_state& interaction) -> void;
    auto hide(dom_interaction_state& interaction) -> void;
    // Esc backs out of a question in Settings, then closes the menu in game, or the page in the main menu.
    auto back(bool wz_in_game) -> void;
    auto instance() const -> std::uint64_t;
    auto wz_close_fired(const input::controls& input) const -> bool;
    auto take_request() -> std::optional<request> { return std::exchange(m_request, std::nullopt); }

private:
    enum class nav_mode : uint8_t { entries,
                                    settings,
                                    hidden };

    auto mode() const -> nav_mode;
    auto fill_nav(const context& context) -> void;
    auto hide_page(page value, dom_interaction_state& interaction) -> void;

    dom_tree*              m_p_tree{};
    handle_dom_node        m_root, m_nav, m_content, m_notice;
    page                   m_page{page::none}, m_built_page{page::none};
    nav_mode               m_built_mode{nav_mode::entries};
    bool                   m_wz_built_in_game{}, m_wz_nav_stale{};
    std::optional<request> m_request;
};
