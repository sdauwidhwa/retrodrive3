#pragma once

#include "input/keymap.hpp"

// The client's scopes and actions. Enumerators are indexes into the compiled keymap.
namespace input {
enum class scope_id : int {
    app,
    ui,
    menu,
    hud,
    window,
    explorer,
    inventory,
    diagnostics,
    settings,
    text,
    game,
    game_view,
    view_look,
    camera_free,
    mode_pilot,
    mode_walker,
    mode_spectator,
    mode_build,
    walker_tools,
    mode_seat,
    count,
};

enum class act : int {
    general_up,
    general_down,
    general_left,
    general_right,

    ui_press,
    ui_scroll,
    ui_focus_next,
    ui_focus_previous,
    ui_confirm,
    ui_pin_tooltip,

    text_extend,
    text_left,
    text_right,
    text_word_left,
    text_word_right,
    text_home,
    text_end,
    text_select_all,
    text_backspace,
    text_delete,
    text_backspace_word,
    text_delete_word,
    text_copy,
    text_cut,
    text_paste,
    text_submit,

    perf_record,
    perf_stop,
    perf_timeline,
    app_settings,
    app_menu,

    window_close,

    diagnostics_fit,
    diagnostics_cpu,
    diagnostics_gpu,
    diagnostics_queue,
    diagnostics_pan,

    inventory_split,

    game_explorer,
    game_factions,
    game_chat,
    game_debug,
    game_lod,
    game_mesh,

    view_look,
    camera_detach,
    camera_zoom,

    look_yaw,
    look_pitch,

    camera_move_x,
    camera_move_y,
    camera_move_z,
    camera_sprint,
    camera_sprint_hold,
    camera_speed,

    terrain_extract,
    terrain_add,
    camera_roll,

    build_slot_1,
    build_slot_2,
    build_slot_3,
    build_slot_4,
    build_slot_5,
    build_slot_6,
    build_slot_7,
    build_slot_8,
    build_slot_9,
    build_spin_x,
    build_spin_y,
    build_spin_z,
    build_reset,
    build_center,
    build_fit,
    build_remove,
    build_attach,
    build_window,
    build_weld,


    pilot_throttle,

    walker_move_x,
    walker_move_y,
    walker_move_z,
    walker_inventory,
    walker_interact,
    walker_extract,
    walker_roll,

    seat_axis_1,
    seat_axis_2,
    seat_axis_3,
    seat_axis_4,
    seat_button_1,
    seat_button_2,
    seat_button_3,
    seat_button_4,
    count,
};

auto game_schema() -> const schema&;
}
