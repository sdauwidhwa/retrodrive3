#include "engine/input/ui_action_map.hpp"

#include <GLFW/glfw3.h>

auto make_default_ui_action_map() -> ui_action_map {
    ui_action_map map;
    map.bind_key(ui_action::confirm, GLFW_KEY_ENTER);
    map.bind_mouse_button(ui_action::confirm, GLFW_MOUSE_BUTTON_LEFT);
    map.bind_key(ui_action::cancel, GLFW_KEY_ESCAPE);
    map.bind_key(ui_action::focus_next, GLFW_KEY_TAB);
    return map;
}
