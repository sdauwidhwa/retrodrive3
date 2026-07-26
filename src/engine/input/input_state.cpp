#include "engine/input/input_state.hpp"

#include <GLFW/glfw3.h>

namespace {

// Exactly one window/one input_state exists in this engine today (same single-instance precedent
// as g_application, see app.cpp) — rendered_window already claims the GLFW window-user-pointer
// slot for itself (glfwSetWindowUserPointer(m_p_window, this) in rendered_window::initialize), so
// install_input_state can't also stash its target there; a module-local pointer is the simplest
// alternative given there's only ever one instance to point at.
input_state* g_p_input_state{nullptr};

auto on_key(GLFWwindow*, int key, int, int action, int) -> void {
    if (g_p_input_state && action != GLFW_REPEAT)
        g_p_input_state->set_key(key, action == GLFW_PRESS);
}

auto on_mouse_button(GLFWwindow*, int button, int action, int) -> void {
    if (g_p_input_state)
        g_p_input_state->set_mouse_button(button, action == GLFW_PRESS);
}

auto on_cursor_position(GLFWwindow* window, double x, double y) -> void {
    if (!g_p_input_state)
        return;

    // GLFW reports cursor position in "screen coordinates" (the window's logical size, e.g.
    // glfwGetWindowSize) — these only equal framebuffer pixel coordinates when the display's
    // content scale is 100%. Everything else this engine hit-tests/lays out/renders against
    // (window.extent(), the UI tree, the render viewport) is in framebuffer pixels, so on any
    // higher-DPI display (very common on Windows out of the box) an unscaled cursor position
    // silently reports the wrong point — clicks land somewhere other than where the cursor visibly
    // is, worse the higher the scale factor. Rescale by the window-size/framebuffer-size ratio so
    // mouse_position() lines up with what's actually drawn.
    int window_width{1};
    int window_height{1};
    glfwGetWindowSize(window, &window_width, &window_height);
    int framebuffer_width{1};
    int framebuffer_height{1};
    glfwGetFramebufferSize(window, &framebuffer_width, &framebuffer_height);

    const float scale_x = window_width > 0 ? static_cast<float>(framebuffer_width) / static_cast<float>(window_width) : 1.0f;
    const float scale_y = window_height > 0 ? static_cast<float>(framebuffer_height) / static_cast<float>(window_height) : 1.0f;

    g_p_input_state->set_mouse_position(glm::vec2{static_cast<float>(x) * scale_x, static_cast<float>(y) * scale_y});
}

auto on_scroll(GLFWwindow*, double x_offset, double y_offset) -> void {
    if (g_p_input_state)
        g_p_input_state->add_scroll_delta(glm::vec2{static_cast<float>(x_offset), static_cast<float>(y_offset)});
}

auto on_window_focus(GLFWwindow*, int focused) -> void {
    // See clear_all()'s own comment: without this, a key held when focus is lost (e.g. alt-tab
    // while walking forward) would never see its release event and would stay "down" forever.
    if (g_p_input_state && !focused)
        g_p_input_state->clear_all();
}

} // namespace

auto input_state::wz_shift_down() const noexcept -> bool {
    return wz_key_down(GLFW_KEY_LEFT_SHIFT) || wz_key_down(GLFW_KEY_RIGHT_SHIFT);
}

auto install_input_state(GLFWwindow* window, input_state& state) -> void {
    g_p_input_state = &state;
    glfwSetKeyCallback(window, on_key);
    glfwSetMouseButtonCallback(window, on_mouse_button);
    glfwSetCursorPosCallback(window, on_cursor_position);
    glfwSetScrollCallback(window, on_scroll);
    glfwSetWindowFocusCallback(window, on_window_focus);
}
