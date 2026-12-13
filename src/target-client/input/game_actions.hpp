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
    game,
    game_view,
    view_look,
    camera_free,
    mode_pilot,
    mode_walker,
    mode_spectator,
    mode_build,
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

    perf_record,
    perf_stop,
    perf_timeline,
    app_settings,

    window_close,

    diagnostics_fit,
    diagnostics_cpu,
    diagnostics_gpu,
    diagnostics_queue,
    diagnostics_pan,

    inventory_split,

    game_explorer,
    game_debug,
    game_lod,
    game_mesh,

    game_save,
    game_create_vessel,
    game_pilot,
    game_walker,
    game_create_crate,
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

    build_frame,
    build_engine,
    build_spin_x,
    build_spin_y,
    build_spin_z,
    build_reset,
    build_center,
    build_remove,
    build_weld,


    pilot_throttle,

    walker_move_x,
    walker_move_y,
    walker_move_z,
    walker_inventory,
    walker_interact,
    count,
};

auto game_schema() -> const schema&;
}
