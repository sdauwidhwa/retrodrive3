#include "input/game_actions.hpp"
#include <stdexcept>
#include <utility>

namespace input {
namespace {
auto held(std::string_view text) -> binding::entry {
    return {*chord_parse(text), continuous_role::held, gesture::press};
}
auto ref(std::string id) -> binding::entry {
    return {std::move(id), continuous_role::held, gesture::press};
}
auto keys(std::initializer_list<std::string_view> texts) -> binding {
    binding out;
    for (const auto text : texts)
        out.entries.push_back(held(text));
    return out;
}
// Repeats while held, like typing.
auto repeated(std::initializer_list<std::string_view> texts) -> binding {
    binding out;
    for (const auto text : texts)
        out.entries.push_back({*chord_parse(text), continuous_role::held, gesture::repeat});
    return out;
}
auto pair(binding::entry positive, binding::entry negative) -> binding {
    return {
        .terms = {{1, {std::move(positive)}}, {-1, {std::move(negative)}}}
    };
}
auto wheel(float scale = 1) -> binding {
    return {.motions = {{motion::wheel_y, scale}}};
}

auto build() -> schema {
    schema     out;
    const auto scope = [&](scope_id id, std::string name, std::string parent = {}, std::string group = {}, scope_declaration flags = {}) {
        if (out.scopes.size() != static_cast<size_t>(id))
            throw std::logic_error("scope " + name + " is out of order");
        flags.id              = std::move(name);
        flags.parent          = std::move(parent);
        flags.exclusive_group = std::move(group);
        out.scopes.push_back(std::move(flags));
    };
    // The pointer is over the UI or the game, and over one UI tree.
    scope(scope_id::app, "app", {}, {}, {.label = "Application", .wz_hover_one_child = true});
    scope(scope_id::ui, "ui", "app", {}, {.label = "Interface", .wz_hover_one_child = true});
    scope(scope_id::menu, "menu", "ui", {}, {.label = "Main menu"});
    scope(scope_id::hud, "hud", "ui", {}, {.label = "HUD", .wz_hover_one_child = true});
    // Every floating window's frame, whatever its tree. The instance names the window.
    scope(scope_id::window, "window", "ui", {}, {.label = "Window"});
    scope(scope_id::explorer, "explorer", "hud", {}, {.label = "Gameplay assets"});
    // Hover only: Shift acts on the window under the pointer.
    scope(scope_id::inventory, "inventory", "hud", {}, {.label = "Inventory", .wz_hover_only = true});
    scope(scope_id::diagnostics, "diagnostics", "ui", {}, {.label = "Profiler and logs", .wz_hover_only = true});
    // Modal: keys being rebound must not also drive the game.
    scope(scope_id::settings, "settings", "ui", {
    },
          {.blocks = {"hud", "game"}, .label = "Settings"});
    // A focused text field: editing keys must not also drive the game.
    scope(scope_id::text, "text", "ui", {
    },
          {.blocks = {"hud", "game"}, .label = "Text field"});
    scope(scope_id::game, "game", "app", {}, {.label = "Game"});
    scope(scope_id::game_view, "game.view", "game", {}, {.label = "View"});
    scope(scope_id::view_look, "view.look", "game.view", {}, {.label = "Looking"});
    // What WASD drives, and which tools the view offers.
    scope(scope_id::camera_free, "camera.free", "game.view", "drive", {.label = "Free camera"});
    scope(scope_id::mode_walker, "mode.walker", "game.view", "drive", {.label = "Character"});
    scope(scope_id::mode_spectator, "mode.spectator", "game.view", "tools", {.label = "Spectator"});
    scope(scope_id::mode_build, "mode.build", "game.view", "tools", {.label = "Build"});
    scope(scope_id::walker_tools, "walker.tools", "game.view", "tools", {.label = "Character tools"});
    // What the hands carry, off while seated.
    scope(scope_id::walker_hands, "walker.hands", "walker.tools", {}, {.label = "Hands"});
    // Seated, the walking keys feed the seat; the HUD labels them with the seat kind's names.
    scope(scope_id::mode_seat, "mode.seat", "mode.walker", {
    },
          {.blocks = {"mode.build", "mode.spectator", "walker.hands"}, .label = "Seat"});
    // At a helm, the camera orbits the vessel; the wheel zooms it rather than picking interactions.
    scope(scope_id::view_orbit, "view.orbit", "mode.seat", {}, {.label = "Vessel orbit"});

    const auto action = [&](act id, std::string name, std::string scope_name, action_kind kind, std::string label, binding defaults, int hint = 0, std::string activates = {}) {
        if (out.actions.size() != static_cast<size_t>(id))
            throw std::logic_error("action " + name + " is out of order");
        out.actions.push_back({std::move(name), std::move(scope_name), kind, std::move(label), std::move(defaults), hint, std::move(activates)});
    };
    using enum action_kind;
    action(act::general_up, "general.up", {}, continuous, "Up", keys({"W"}));
    action(act::general_down, "general.down", {}, continuous, "Down", keys({"S"}));
    action(act::general_left, "general.left", {}, continuous, "Left", keys({"A"}));
    action(act::general_right, "general.right", {}, continuous, "Right", keys({"D"}));
    action(act::general_inspect, "general.inspect", {}, once, "Inspect", keys({"Ctrl+LMB"}));

    action(act::ui_press, "ui.press", "ui", continuous, "Press", keys({"LMB"}));
    action(act::ui_scroll, "ui.scroll", "ui", axis, "Scroll", wheel());
    action(act::ui_focus_next, "ui.focus_next", "ui", once, "Next", keys({"Tab"}));
    action(act::ui_focus_previous, "ui.focus_previous", "ui", once, "Previous", keys({"Shift+Tab"}));
    action(act::ui_confirm, "ui.confirm", "ui", once, "Confirm", keys({"Enter", "NumEnter"}));
    action(act::ui_pin_tooltip, "ui.pin_tooltip", "ui", once, "Pin tooltip", keys({"RMB"}));
    action(act::ui_inspect, "ui.inspect", "ui", once, "Inspect", {.entries = {ref("general.inspect")}});

    action(act::text_extend, "text.extend", "text", continuous, "Extend selection", keys({"Shift"}));
    action(act::text_left, "text.left", "text", once, "Caret left", repeated({"Left"}));
    action(act::text_right, "text.right", "text", once, "Caret right", repeated({"Right"}));
    action(act::text_word_left, "text.word_left", "text", once, "Word left", repeated({"Ctrl+Left"}));
    action(act::text_word_right, "text.word_right", "text", once, "Word right", repeated({"Ctrl+Right"}));
    action(act::text_home, "text.home", "text", once, "Start", keys({"Home", "Up"}));
    action(act::text_end, "text.end", "text", once, "End", keys({"End", "Down"}));
    action(act::text_select_all, "text.select_all", "text", once, "Select all", keys({"Ctrl+A"}));
    action(act::text_backspace, "text.backspace", "text", once, "Delete back", repeated({"Bksp"}));
    action(act::text_delete, "text.delete", "text", once, "Delete", repeated({"Del"}));
    action(act::text_backspace_word, "text.backspace_word", "text", once, "Delete word back", repeated({"Ctrl+Bksp"}));
    action(act::text_delete_word, "text.delete_word", "text", once, "Delete word", repeated({"Ctrl+Del"}));
    action(act::text_copy, "text.copy", "text", once, "Copy", keys({"Ctrl+C", "Ctrl+Ins"}));
    action(act::text_cut, "text.cut", "text", once, "Cut", keys({"Ctrl+X", "Shift+Del"}));
    action(act::text_paste, "text.paste", "text", once, "Paste", keys({"Ctrl+V", "Shift+Ins"}));
    action(act::text_submit, "text.submit", "text", once, "Submit", keys({"Enter", "NumEnter"}));

    action(act::perf_record, "perf.record", "app", once, "Record", keys({"F6"}));
    action(act::perf_stop, "perf.stop", "app", once, "Stop", keys({"F7"}));
    action(act::perf_timeline, "perf.timeline", "app", once, "Profiler", keys({"Ctrl+F8"}));
    action(act::app_settings, "app.settings", "app", once, "Settings", keys({"F1"}));
    action(act::app_menu, "app.menu", "app", once, "Menu", keys({"F10"}));

    action(act::window_close, "window.close", "window", once, "Close window", keys({"Esc"}), 10);

    action(act::diagnostics_fit, "diagnostics.fit", "diagnostics", once, "Fit", keys({"Home"}));
    action(act::diagnostics_cpu, "diagnostics.cpu", "diagnostics", once, "CPU", keys({"C"}));
    action(act::diagnostics_gpu, "diagnostics.gpu", "diagnostics", once, "GPU", keys({"G"}));
    action(act::diagnostics_queue, "diagnostics.queue", "diagnostics", once, "Queue", keys({"Q"}));
    action(act::diagnostics_pan, "diagnostics.pan", "diagnostics", continuous, "Wheel scrolls", keys({"Shift"}));

    action(act::inventory_split, "inventory.split", "inventory", continuous, "Drag half a stack", keys({"Shift"}));

    action(act::game_explorer, "game.explorer", "game", once, "Assets", keys({"F2"}));
    action(act::game_factions, "game.factions", "game", once, "Factions", keys({"Ctrl+F2"}));
    action(act::game_chat, "game.chat", "game", once, "Chat", keys({"Y"}));
    action(act::game_debug, "game.debug", "game", once, "Debug overlay", keys({"F3"}));
    action(act::game_lod, "game.lod", "game", once, "Terrain LOD colors", keys({"F4"}));
    action(act::game_mesh, "game.mesh", "game", once, "Terrain mesh", keys({"F5"}));

    action(act::view_look, "view.look", "game.view", continuous, "Look", keys({"RMB"}), 20, "view.look");
    action(act::camera_detach, "camera.detach", "game.view", once, "Free camera", keys({"V"}), 4);
    action(act::game_build, "game.build", "game.view", once, "Build", keys({"B"}), 4);
    action(act::camera_zoom, "camera.zoom", "view.orbit", axis, "Zoom", wheel(), 5);
    action(act::game_inspect, "game.inspect", "game.view", once, "Inspect", {.entries = {ref("general.inspect")}}, 3);

    action(act::look_yaw, "look.yaw", "view.look", axis, "Turn", {.motions = {{motion::mouse_x, 1}}});
    action(act::look_pitch, "look.pitch", "view.look", axis, "Tilt", {.motions = {{motion::mouse_y, 1}}});

    action(act::camera_move_x, "camera.move_x", "camera.free", axis, "Strafe", pair(ref("general.right"), ref("general.left")), 18);
    action(act::camera_move_y, "camera.move_y", "camera.free", axis, "Rise", pair(held("Space"), held("LCtrl")), 17);
    action(act::camera_move_z, "camera.move_z", "camera.free", axis, "Move", pair(ref("general.up"), ref("general.down")), 19);
    action(act::camera_sprint, "camera.sprint", "camera.free", once, "Start sprint", {});
    action(act::camera_sprint_hold, "camera.sprint_hold", "camera.free", continuous, "Sprint", keys({"Shift"}), 16);
    action(act::camera_speed, "camera.speed", "camera.free", axis, "Speed", wheel(), 15);

    action(act::terrain_extract, "terrain.extract", "mode.spectator", once, "Dig", keys({"LMB"}), 14);
    action(act::terrain_add, "terrain.add", "mode.spectator", once, "Fill", keys({"MMB"}), 13);
    // Roll lives with the tools, since build mode rolls parts with the same keys.
    action(act::camera_roll, "camera.roll", "mode.spectator", axis, "Roll", pair(held("E"), held("Q")), 12);

    // The part palette shows these keys, so they have no hint.
    for (int slot = 1; slot <= 9; ++slot) {
        const auto digit = std::to_string(slot);
        action(static_cast<act>(std::to_underlying(act::build_slot_1) + slot - 1), "build.slot_" + digit, "mode.build", once, "Part slot " + digit, keys({digit}));
    }
    action(act::build_spin_x, "build.spin_x", "mode.build", axis, "Pitch part", pair(held("R"), held("F")), 12);
    action(act::build_spin_y, "build.spin_y", "mode.build", axis, "Yaw part", pair(held("Z"), held("X")), 11);
    action(act::build_spin_z, "build.spin_z", "mode.build", axis, "Roll part", pair(held("Q"), held("E")), 10);
    action(act::build_reset, "build.reset", "mode.build", once, "Reset rotation", keys({"0"}), 9);
    action(act::build_center, "build.center", "mode.build", continuous, "Center on face", keys({"LAlt"}), 8);
    action(act::build_fit, "build.fit", "mode.build", once, "Fit corridor between ends", keys({"G"}), 6);
    action(act::build_remove, "build.remove", "mode.build", once, "Remove aimed part or connection", keys({"Del"}), 7);
    action(act::build_attach, "build.attach", "mode.build", once, "Attach aimed loose part to the vessel, or detach aimed part", keys({"T"}), 5);
    action(act::build_window, "build.window", "mode.build", once, "Show or hide the Build window", keys({"O"}), 4);
    action(act::build_weld, "build.weld", "mode.build", once, "Weld or connect", keys({"LMB"}), 15);

    action(act::walker_move_x, "walker.move_x", "mode.walker", axis, "Strafe", pair(ref("general.right"), ref("general.left")), 18);
    action(act::walker_move_y, "walker.move_y", "mode.walker", axis, "Jump / thrust", pair(held("Space"), held("LCtrl")), 17);
    action(act::walker_move_z, "walker.move_z", "mode.walker", axis, "Walk", pair(ref("general.up"), ref("general.down")), 19);
    action(act::walker_inventory, "walker.inventory", "mode.walker", once, "Inventory", keys({"I"}), 16);
    action(act::walker_interaction_pick, "walker.interaction_pick", "mode.walker", axis, "Pick interaction", wheel(), 15);
    action(act::walker_interaction_confirm, "walker.interaction_confirm", "walker.tools", once, "Interact", keys({"F"}), 14);
    action(act::walker_throw, "walker.throw", "walker.hands", continuous, "Set down, hold to throw", keys({"G"}), 14);
    action(act::walker_roll, "walker.roll", "walker.tools", axis, "Roll", pair(held("E"), held("Q")), 13);
    // Quick items by their numbers in the inventory window, so they have no hint.
    for (int slot = 1; slot <= 9; ++slot)
        action(static_cast<act>(std::to_underlying(act::walker_hold_1) + slot - 1), "walker.hold_" + std::to_string(slot), "walker.tools", once, "Hold quick item " + std::to_string(slot) + " in main hand", keys({std::to_string(slot)}));
    for (int slot = 1; slot <= 9; ++slot)
        action(static_cast<act>(std::to_underlying(act::walker_hold_off_1) + slot - 1), "walker.hold_off_" + std::to_string(slot), "walker.tools", once, "Hold quick item " + std::to_string(slot) + " in off hand", keys({"Shift+" + std::to_string(slot)}));

    action(act::seat_axis_1, "seat.axis_1", "mode.seat", axis, "Seat axis 1", pair(ref("general.right"), ref("general.left")), 22);
    action(act::seat_axis_2, "seat.axis_2", "mode.seat", axis, "Seat axis 2", pair(ref("general.up"), ref("general.down")), 22);
    action(act::seat_axis_3, "seat.axis_3", "mode.seat", axis, "Seat axis 3", pair(held("Space"), held("LCtrl")), 22);
    action(act::seat_axis_4, "seat.axis_4", "mode.seat", axis, "Seat axis 4", pair(held("T"), held("G")), 22);
    action(act::seat_button_1, "seat.button_1", "mode.seat", continuous, "Seat button 1", keys({"LMB"}), 21);
    action(act::seat_button_2, "seat.button_2", "mode.seat", continuous, "Seat button 2", keys({"Z"}), 21);
    action(act::seat_button_3, "seat.button_3", "mode.seat", continuous, "Seat button 3", keys({"X"}), 21);
    action(act::seat_button_4, "seat.button_4", "mode.seat", continuous, "Seat button 4", keys({"C"}), 21);
    if (out.scopes.size() != static_cast<size_t>(scope_id::count) || out.actions.size() != static_cast<size_t>(act::count))
        throw std::logic_error("the game schema does not match its enumerations");
    return out;
}
}

auto game_schema() -> const schema& {
    static const schema declarations = build();
    return declarations;
}
}
