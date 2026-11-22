#pragma once

#include "input/input_state.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

// Named UI actions, not raw key/button codes — just enough abstraction for interaction (click,
// dismiss, keyboard focus navigation) to query "was this action pressed" without hardcoding GLFW
// codes at every call site. Not a general rebinding system; see the plan this follows.
enum class ui_action : std::uint8_t {
    confirm,
    cancel,
    focus_next,
    focus_previous,
    count, // sentinel: number of actions, not a real one
};

struct ui_action_binding {
    int key{-1};
    int mouse_button{-1};
};

class ui_action_map {
public:
    auto binding(ui_action action) const noexcept -> const ui_action_binding& { return m_v_bindings[index_of(action)]; }

    auto bind_key(ui_action action, int key) noexcept -> void {
        m_v_bindings[index_of(action)].key = key;
    }

    auto bind_mouse_button(ui_action action, int button) noexcept -> void {
        m_v_bindings[index_of(action)].mouse_button = button;
    }

    auto wz_down(ui_action action, const input_state& state) const noexcept -> bool {
        const ui_action_binding& binding = m_v_bindings[index_of(action)];
        return (binding.key >= 0 && state.wz_key_down(binding.key)) ||
               (binding.mouse_button >= 0 && state.wz_mouse_button_down(binding.mouse_button));
    }

    auto wz_pressed(ui_action action, const input_state& state) const noexcept -> bool {
        const ui_action_binding& binding = m_v_bindings[index_of(action)];
        return (binding.key >= 0 && state.wz_key_pressed(binding.key)) ||
               (binding.mouse_button >= 0 && state.wz_mouse_button_pressed(binding.mouse_button));
    }

    auto wz_released(ui_action action, const input_state& state) const noexcept -> bool {
        const ui_action_binding& binding = m_v_bindings[index_of(action)];
        return (binding.key >= 0 && state.wz_key_released(binding.key)) ||
               (binding.mouse_button >= 0 && state.wz_mouse_button_released(binding.mouse_button));
    }

private:
    static auto index_of(ui_action action) noexcept -> std::size_t {
        return static_cast<std::size_t>(action);
    }

    std::array<ui_action_binding, static_cast<std::size_t>(ui_action::count)> m_v_bindings;
};

// confirm -> Enter or left click, cancel -> Escape, focus_next -> Tab. focus_previous is
// deliberately left unbound here: it's the same physical key as focus_next (Tab), disambiguated
// by a Shift modifier check where it's consumed (dom_interaction), not by binding two actions to
// one key — a binding is a single key/button, not a modifier combination. Defined in the .cpp
// (not inline here) because it touches real GLFW_KEY_*/GLFW_MOUSE_BUTTON_* constants — see
// input_state.hpp's forward-declaration comment for why this header stays GLFW-free.
auto make_default_ui_action_map() -> ui_action_map;
