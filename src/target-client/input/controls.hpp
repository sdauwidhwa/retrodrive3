#pragma once

#include "input/game_actions.hpp"
#include "input/resolver.hpp"
#include <glm/ext/vector_float2.hpp>

struct GLFWwindow;

namespace input {
// Where a focused text field shows its caret, in framebuffer pixels.
struct text_caret {
    glm::vec2 position{};
    float     height{};

    auto operator==(const text_caret&) const -> bool = default;
};

// Window events in, actions out. Pointer position is the one raw value the UI reads directly.
class controls {
public:
    explicit controls(const input::keymap& settings = {});
    // Everything held ends, as when focus is lost.
    auto set_keymap(const input::keymap& settings) -> void;

    // Claims the key, character, mouse button, cursor, scroll and focus callbacks of the window.
    auto install(GLFWwindow* window) -> void;
    auto update(std::span<const scope_request> scopes) -> void;

    // While a text field has focus, typing keys go to it before any binding. On Windows the input
    // method is on only then, its own windows at the caret, so it cannot swallow game keys.
    // Applied by the next update.
    auto set_text_input(std::optional<text_caret> caret) -> void { m_text_request = caret; }
    // Characters typed before the last update; never control characters or surrogates.
    auto typed() const -> std::u32string_view { return m_typed; }
    auto clipboard() const -> std::u32string;
    auto set_clipboard(std::u32string_view text) const -> void;

    // Until a chord is captured, buttons go to the capture instead of the bindings. The chord ends
    // at the first release; Esc alone or a focus loss cancels. Left and right modifier keys are
    // captured as either side.
    auto begin_capture() -> void;
    auto cancel_capture() -> void { m_capture.reset(); }
    auto wz_capturing() const -> bool { return m_capture && !m_capture->wz_done; }
    // The captured chord, once. Empty while capturing and after a cancel.
    auto take_capture() -> std::optional<chord>;

    auto mouse_position() const -> glm::vec2 { return m_mouse_position; }
    auto count(act action) const -> int;
    auto fired(act action) const -> bool { return count(action) > 0; }
    // Fired in the scope instance given, such as one window's frame.
    auto fired_in(act action, uint64_t instance) const -> bool {
        return std::ranges::any_of(m_resolver.changes(), [&](const resolver::change& item) { return item.action == index(action) && item.kind == resolver::change_kind::fired && item.instance == instance; });
    }
    auto started(act action) const -> bool { return m_resolver.count(index(action), resolver::change_kind::started) > 0; }
    auto ended(act action) const -> bool { return m_resolver.count(index(action), resolver::change_kind::ended) > 0; }
    auto active(act action) const -> bool { return m_resolver.wz_active(index(action)); }
    auto armed(int action) const -> bool { return m_resolver.wz_armed(action); }
    auto axis(act action) const -> resolver::axis_value { return m_resolver.axis(index(action)); }
    auto scope_active(scope_id scope) const -> bool { return m_resolver.wz_scope_active(static_cast<int>(scope)); }
    // On the pointer's hover chain: no UI in front of it under the pointer.
    auto scope_hovered(scope_id scope) const -> bool { return m_resolver.wz_scope_hovered(static_cast<int>(scope)); }
    // A click on a button that names the action, reported as fired by the next update.
    auto trigger(int action) -> void { m_v_clicked.push_back(action); }

    // A second keymap fed the same events, to try a draft before applying it. It reaches only the
    // scopes the caller requests, so the game and the UI do not hear it.
    auto set_preview(const keymap_compiled* p_keymap) -> void;
    auto set_preview_scopes(std::span<const scope_request> scopes) -> void { m_v_preview_scopes.assign(scopes.begin(), scopes.end()); }
    auto preview() const -> const resolver* { return m_preview ? &*m_preview : nullptr; }

    auto keymap() const -> const keymap_compiled& { return m_resolver.keymap(); }
    auto keys_text(act action) const -> std::string { return keys_text(index(action)); }
    auto keys_text(int action) const -> std::string;
    // Bound actions of the active scopes, one per line, highest priority first.
    // labels replaces the declared labels of the actions it names.
    auto hints(std::span<const act> hidden = {}, std::span<const std::pair<act, std::string>> labels = {}) const -> std::string;

    // Callback plumbing.
    auto push(event value) -> void { m_v_events.push_back(std::move(value)); }
    auto type(char32_t codepoint) -> void;
    auto move_cursor(glm::vec2 position, double time) -> void;
    auto scroll(glm::vec2 offset, double time) -> void;

private:
    struct capture_state {
        std::vector<source>  v_down;
        source               terminal;
        std::optional<chord> result;
        bool                 wz_done{};
    };

    static auto index(act action) -> int { return static_cast<int>(action); }
    auto        capture(const event& item) -> bool; // True when the capture takes the event.
    auto        apply_text_input() -> void;

    resolver                     m_resolver;
    std::optional<resolver>      m_preview;
    std::vector<scope_request>   m_v_preview_scopes;
    std::vector<event>           m_v_events;
    std::vector<int>             m_v_triggered, m_v_clicked;
    std::optional<capture_state> m_capture;
    size_t                       m_capture_from{};
    GLFWwindow*                  m_p_window{};
    std::u32string               m_typed, m_typing;
    std::optional<text_caret>    m_text_request, m_text_applied;
    bool                         m_wz_text_known{};
    glm::vec2                    m_mouse_position{-1, -1};
    glm::vec2                    m_wheel_steps{};
    bool                         m_wz_cursor_known{};
};
}
