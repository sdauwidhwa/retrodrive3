#pragma once

#include <array>
#include <cstddef>

#include <glm/ext/vector_float2.hpp>

// Forward-declared rather than #include <GLFW/glfw3.h> here — see input_events.hpp's own comment
// for why (GLFW_INCLUDE_VULKAN ordering hazard). install_input_state (input_state.cpp) needs the
// real GLFW declarations and has no such constraint.
struct GLFWwindow;

// Real per-frame-pollable keyboard/mouse state — the "real input-state system (key/mouse state
// queries, action mapping, etc.)" input_events.hpp's own comment says is meant to eventually be
// built on top of raw event logging. Populated by GLFW callbacks (install_input_state, below) and
// queried once per rendered frame; new_frame() must be called once per frame, before
// rendered_window::poll_events(), so this-frame press/release edges reflect events that arrive
// during that poll rather than being cleared again before anything reads them.
class input_state {
public:
    // Verified against glfw3.h's GLFW_KEY_LAST (== GLFW_KEY_MENU == 348) and
    // GLFW_MOUSE_BUTTON_LAST (== GLFW_MOUSE_BUTTON_8 == 7) — not included directly here (see the
    // forward-declaration comment above), so sized from the known constant rather than the macro.
    static constexpr int k_key_code_count{349};
    static constexpr int k_mouse_button_count{8};

    auto wz_key_down(int key) const noexcept -> bool {
        return key >= 0 && key < k_key_code_count && m_v_key_down[static_cast<std::size_t>(key)];
    }

    auto wz_key_pressed(int key) const noexcept -> bool {
        return key >= 0 && key < k_key_code_count && m_v_key_pressed[static_cast<std::size_t>(key)];
    }

    auto wz_key_released(int key) const noexcept -> bool {
        return key >= 0 && key < k_key_code_count && m_v_key_released[static_cast<std::size_t>(key)];
    }

    auto wz_mouse_button_down(int button) const noexcept -> bool {
        return button >= 0 && button < k_mouse_button_count && m_v_mouse_button_down[static_cast<std::size_t>(button)];
    }

    auto wz_mouse_button_pressed(int button) const noexcept -> bool {
        return button >= 0 && button < k_mouse_button_count && m_v_mouse_button_pressed[static_cast<std::size_t>(button)];
    }

    auto wz_mouse_button_released(int button) const noexcept -> bool {
        return button >= 0 && button < k_mouse_button_count && m_v_mouse_button_released[static_cast<std::size_t>(button)];
    }

    auto mouse_position() const noexcept -> glm::vec2 {
        return m_mouse_position;
    }

    auto scroll_delta() const noexcept -> glm::vec2 {
        return m_scroll_delta;
    }

    auto clear_pointer() noexcept -> void {
        m_mouse_position = {-1, -1};
        m_scroll_delta = {};
        m_v_mouse_button_down.fill(false);
        m_v_mouse_button_pressed.fill(false);
        m_v_mouse_button_released.fill(false);
    }

    auto wz_any_mouse_button_down() const noexcept -> bool {
        for (bool down : m_v_mouse_button_down)
            if (down)
                return true;
        return false;
    }

    auto clear_keyboard() noexcept -> void {
        m_v_key_down.fill(false);
        m_v_key_pressed.fill(false);
        m_v_key_released.fill(false);
    }

    // True if either shift key is held — e.g. dom_interaction's Shift+Tab focus-navigation check.
    // Declared here rather than inlined so callers never need their own GLFW_KEY_LEFT/RIGHT_SHIFT
    // constant (defined in input_state.cpp, the one place this class touches real GLFW key codes
    // directly — see the forward-declaration comment above for why).
    auto wz_shift_down() const noexcept -> bool;

    // Clears this-frame press/release edges and the scroll delta — call once per rendered frame,
    // before rendered_window::poll_events() (see the class comment for why).
    auto new_frame() noexcept -> void {
        m_v_key_pressed.fill(false);
        m_v_key_released.fill(false);
        m_v_mouse_button_pressed.fill(false);
        m_v_mouse_button_released.fill(false);
        m_scroll_delta = {0.0f, 0.0f};
    }

    // Resets every key/button to up and clears pending edges — called on window focus loss (see
    // install_input_state's focus callback) since GLFW never synthesizes release events for keys
    // still held when focus is lost, which would otherwise leave wz_key_down() stuck true for a
    // key nobody is physically holding anymore.
    auto clear_all() noexcept -> void {
        m_v_key_down.fill(false);
        m_v_mouse_button_down.fill(false);
        new_frame();
    }

    // Callback plumbing — set by install_input_state's GLFW callbacks, not meant as general API.
    auto set_key(int key, bool wz_down) noexcept -> void {
        if (key < 0 || key >= k_key_code_count)
            return;
        const auto index = static_cast<std::size_t>(key);
        if (wz_down && !m_v_key_down[index])
            m_v_key_pressed[index] = true;
        if (!wz_down && m_v_key_down[index])
            m_v_key_released[index] = true;
        m_v_key_down[index] = wz_down;
    }

    auto set_mouse_button(int button, bool wz_down) noexcept -> void {
        if (button < 0 || button >= k_mouse_button_count)
            return;
        const auto index = static_cast<std::size_t>(button);
        if (wz_down && !m_v_mouse_button_down[index])
            m_v_mouse_button_pressed[index] = true;
        if (!wz_down && m_v_mouse_button_down[index])
            m_v_mouse_button_released[index] = true;
        m_v_mouse_button_down[index] = wz_down;
    }

    auto set_mouse_position(glm::vec2 position) noexcept -> void {
        m_mouse_position = position;
    }

    auto add_scroll_delta(glm::vec2 delta) noexcept -> void {
        m_scroll_delta += delta;
    }

private:
    std::array<bool, k_key_code_count> m_v_key_down{};
    std::array<bool, k_key_code_count> m_v_key_pressed{};
    std::array<bool, k_key_code_count> m_v_key_released{};

    std::array<bool, k_mouse_button_count> m_v_mouse_button_down{};
    std::array<bool, k_mouse_button_count> m_v_mouse_button_pressed{};
    std::array<bool, k_mouse_button_count> m_v_mouse_button_released{};

    glm::vec2 m_mouse_position{0.0f};
    glm::vec2 m_scroll_delta{0.0f};
};

// Claims the key, mouse-button, cursor-position, scroll, and window-focus GLFW callback slots.
// Mutually exclusive at runtime with install_input_event_logging (GLFW allows exactly one
// callback per slot per window — installing this after that one silently replaces it, and vice
// versa); use one or the other, not both, on a given window. Does NOT claim window
// size/close/iconify (rendered_window/app-level code already own what they need from those, and
// none of it is "input" in the sense this class models).
auto install_input_state(GLFWwindow* window, input_state& state) -> void;
