#pragma once

#include "input/keymap.hpp"
#include <span>

namespace input {
struct event {
    struct button {
        source value;
        bool   wz_down{};
    };
    struct movement {
        motion source{};
        float  delta{};
    };
    // Window focus lost: everything ends without firing.
    struct focus_lost {};

    double                                     time{};
    std::variant<button, movement, focus_lost> what;
};

// A scope the app wants active. The hover chain is listed first and reaches mouse buttons, wheel
// steps and motion; other requests (focus chain, layers) reach keys only. An instance names the
// element or entity behind the scope: when it changes, the scope is left and entered again. A held
// mouse button binding keeps its scope and instance until release unless its scope is blocked.
struct scope_request {
    int      scope{};
    uint64_t instance{};
    bool     wz_hover{};
};

// Turns ordered events into the three kinds of action information. See docs/input.md.
class resolver {
public:
    enum class change_kind : uint8_t { fired,
                                       started,
                                       ended };
    struct change {
        int         action{};
        change_kind kind{};
        uint64_t    instance{}; // Of the action's scope.
    };
    struct axis_value {
        float value{}, delta{};
    };

    explicit resolver(keymap_compiled keymap);

    auto keymap() const -> const keymap_compiled& { return m_keymap; }
    // Ancestors and activated scopes are added, blocked ones removed.
    auto update(std::span<const event> events, std::span<const scope_request> scopes, double now) -> void;
    // A focused text field takes typing keys (no Ctrl, Alt or Super held) before any binding.
    auto set_text_capture(bool wz_capture) -> void { m_wz_text_capture = wz_capture; }

    // Once firings and continuous starts and ends of the last update, in order.
    auto changes() const -> std::span<const change> { return m_v_changes; }
    auto count(int action, change_kind kind) const -> int;
    auto wz_fired(int action) const -> bool { return count(action, change_kind::fired) > 0; }
    auto wz_active(int action) const -> bool;
    // A binding of the action is held, whether or not it has fired: a bound button looks pressed.
    auto wz_armed(int action) const -> bool;
    auto axis(int action) const -> axis_value;
    auto wz_scope_active(int scope) const -> bool { return m_v_scope_active[scope]; }
    auto wz_scope_hovered(int scope) const -> bool { return m_v_scope_pointer[scope]; }
    auto scope_instance(int scope) const -> uint64_t { return m_v_scope_instance[scope]; }

private:
    struct armed {
        int      entry{};
        double   since{}, next_repeat{};
        uint64_t instance{};
        bool     wz_fired{}, wz_cancelled{};
    };
    struct axis_state {
        float linear{}, linger{}, delta{};
    };

    auto wz_down(source value) const -> bool;
    auto wz_reaches(const keymap_compiled::entry& entry) const -> bool;
    auto wz_typing(source value) const -> bool;
    auto set_state(int state, bool wz_on, uint64_t instance) -> void;
    auto trigger(const keymap_compiled::entry& entry, uint64_t instance) -> void;
    auto refresh_scopes() -> void;
    auto advance(double time) -> void;
    auto press(source value, double time) -> void;
    auto release(source value, double time) -> void;
    auto lose_focus() -> void;

    keymap_compiled            m_keymap;
    std::vector<scope_request> m_v_requested;
    std::vector<bool>          m_v_scope_active, m_v_scope_pointer, m_v_state_on;
    std::vector<uint64_t>      m_v_scope_instance, m_v_state_instance;
    std::vector<source>        m_v_down;
    std::vector<armed>         m_v_armed;
    std::vector<change>        m_v_changes;
    std::vector<axis_state>    m_v_axis;
    double                     m_time{};
    bool                       m_wz_text_capture{};
};
}
