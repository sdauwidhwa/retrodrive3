#include "app.hpp"
#include "engine/exception.hpp"
#include "engine/gameplay/client_state.hpp"
#include "engine/gameplay/game_state.hpp"
#include "engine/graphics/renderer.hpp"
#include "engine/input/input_state.hpp"
#include "engine/input/ui_action_map.hpp"
#include "engine/log/log.hpp"
#include "engine/log/log_sink.hpp"
#include "engine/perf/zone_ring.hpp"
#include "engine/ui/dom_interaction.hpp"
#include "engine/ui/dom_layout.hpp"
#include "engine/ui/dom_node.hpp"
#include "engine/ui/dom_render.hpp"
#include "engine/world/terrain_coord.hpp"
#include "engine/world/terrain_topology.hpp"

#include <GLFW/glfw3.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

#include <fmt/format.h>
#include <glm/common.hpp>
#include <glm/trigonometric.hpp>

namespace {

using smoke_clock = std::chrono::steady_clock;

std::unique_ptr<application> g_application;

constexpr std::uint32_t smoke_window_width{1280};
constexpr std::uint32_t smoke_window_height{720};

// Fixed-timestep gameplay loop ("fix your timestep"): gameplay_tick always advances by exactly
// smoke_fixed_dt, decoupled from the render/display rate, so simulation behavior (physics,
// spawn/lifespan timing) is deterministic regardless of how fast frames actually render.
// smoke_max_frame_time clamps how much *real* time one rendered frame is allowed to feed into the
// accumulator, so a stall (e.g. a debugger pause) can't force a long burst of catch-up ticks that
// takes even longer to render, digging the delay deeper (the classic "spiral of death").
constexpr float smoke_fixed_dt{1.0f / 60.0f};
constexpr float smoke_max_frame_time{0.25f};

// --path-saved-game is a folder that can hold multiple saves; there's no save-management UI yet
// to list/pick among them, so the menu's New Game/Load Game buttons always resolve to this one
// slot for now — a placeholder reserved for a future picker to replace, not a permanent design.
constexpr std::string_view k_default_save_slot{"my_world"};

auto resolve_save_slot_path(const path_config& paths, std::string_view slot_name) -> std::filesystem::path {
    return paths.saved_game.front() / slot_name;
}

enum class app_mode : std::uint8_t { main_menu, in_game };

// What a CLI invocation resolved to — distinct from app_mode, since three of these five
// possibilities (create_saved_game, multiplayer_join, headless_server) never reach the main loop
// at all; they're handled and exited before any window/renderer exists.
enum class launch_mode : std::uint8_t { menu, load_game, create_saved_game, multiplayer_join, headless_server };

auto resolve_launch_mode(const launch_options& options) -> launch_mode {
    int         count = 0;
    launch_mode mode  = launch_mode::menu;

    if (options.load_game_path) {
        ++count;
        mode = launch_mode::load_game;
    }
    if (options.create_saved_game_path) {
        ++count;
        mode = launch_mode::create_saved_game;
    }
    if (options.multiplayer_join_target) {
        ++count;
        mode = launch_mode::multiplayer_join;
    }
    if (options.headless_server_port) {
        ++count;
        mode = launch_mode::headless_server;
    }

    if (count > 1)
        throw engine_exception(engine_error_code::application_launch_mode_conflict);
    return mode;
}

// Set by a menu button's on_click (captured by reference), checked once per frame — a small flag
// rather than a generic event bus, since there are exactly three buttons that need one (Quit is
// handled directly by its own on_click via rendered_window::request_close(), no flag needed).
enum class menu_action : std::uint8_t { none, new_game, load_game, multiplayer };

// Menu-mode's counterpart to render_tick: submits the UI tree and an otherwise-empty render_scene
// (no 3D camera math — there's nothing to project in 3D while on the menu).
auto render_menu_frame(renderer& engine, render_scene& scene, const dom_tree& ui_tree, const dom_render& ui_renderer) -> void {
    ui_renderer.submit(ui_tree, ui_tree.root(), engine.begin_frame_uploads(), scene);
    const render_submit_desc submit{.p_scene = &scene};
    engine.render_submit(submit);
}

// dom_node::text is UTF-32; every debug line below is plain ASCII (digits/letters/punctuation),
// which maps 1:1 onto the first 128 Unicode code points — a byte-for-byte widen is exact here,
// unlike the general UTF-8 decode a user-facing string would need.
auto to_u32string(std::string_view text) -> std::u32string {
    return std::u32string(text.begin(), text.end());
}

auto root_biome_name(terrain_topology::root_biome biome) noexcept -> std::string_view {
    switch (biome) {
    case terrain_topology::root_biome::void_space:
        return "void_space";
    case terrain_topology::root_biome::cylinder:
        return "cylinder";
    case terrain_topology::root_biome::conjunction:
        return "conjunction";
    }
    return "?";
}

// Minecraft-F3-styled debug readout: FPS, world position, chunk coordinates at the leaf and
// coarsest LOD levels (with the in-chunk local cell), facing, current topology biome/depth, and
// the spectator's current move speed. Built fresh every frame straight from live client/game_state
// — no cached/smoothed state — since this is a debug aid, not real UI.
auto build_debug_text(const client_state& client, const game_state& state, float frame_time) -> std::u32string {
    const terrain_layout_params& layout   = state.terrain.layout();
    const auto&                   topology = state.terrain.generation().topology;
    const glm::dvec3               position = client.camera.position;

    const auto chunk_and_local = [&](terrain_lod level) {
        const glm::i64vec3 cell_index  = terrain_coord::world_to_cell_index(position, layout.cell_size(level));
        const glm::i64vec3 chunk_coord = terrain_coord::chunk_coord_of_cell_index(cell_index, layout.cells_per_chunk_axis);
        const glm::ivec3    local        = terrain_coord::local_cell_of_cell_index(cell_index, layout.cells_per_chunk_axis);
        return std::pair{chunk_coord, local};
    };
    const auto [leaf_chunk, leaf_local]         = chunk_and_local(layout.finest_level());
    const auto [coarsest_chunk, coarsest_local] = chunk_and_local(layout.coarsest_level());

    // Full pyramid depth for an accurate on-screen readout — a one-off query, not the per-cell
    // generation hot path, so there's no reason to settle for a cheaper partial walk here.
    const int                                 level_count = static_cast<int>(topology.pyramid_levels.size());
    const terrain_topology::topology_sample sample      = terrain_topology::sample_topology(topology, position, level_count);

    return to_u32string(fmt::format(
        "RetroDrive Debug (F3)\n"
        "FPS: {:.0f} ({:.1f} ms)\n"
        "XYZ: {:.2f} / {:.2f} / {:.2f}\n"
        "Chunk (leaf): {} {} {}  local {} {} {}\n"
        "Chunk (coarsest): {} {} {}  local {} {} {}\n"
        "Facing: yaw {:.1f}  pitch {:.1f}\n"
        "Topology: {}  depth {:.2f} m\n"
        "Spectator speed: {:.2f} m/s",
        frame_time > 0.0f ? 1.0f / frame_time : 0.0f,
        frame_time * 1000.0f,
        position.x,
        position.y,
        position.z,
        leaf_chunk.x,
        leaf_chunk.y,
        leaf_chunk.z,
        leaf_local.x,
        leaf_local.y,
        leaf_local.z,
        coarsest_chunk.x,
        coarsest_chunk.y,
        coarsest_chunk.z,
        coarsest_local.x,
        coarsest_local.y,
        coarsest_local.z,
        glm::degrees(client.camera_yaw),
        glm::degrees(client.camera_pitch),
        root_biome_name(sample.biome),
        sample.depth,
        client.spectator_move_speed));
}

} // namespace

auto application::initialize(int argc, const char** argv) -> application& {
    if (g_application)
        throw std::logic_error("application is already initialized");

    g_application.reset(new application);
    g_application->parse_and_save_process_args(argc, argv);
    return *g_application;
}

auto application::instance() -> application& {
    if (!g_application)
        throw std::logic_error("application is not initialized");
    return *g_application;
}

auto application::wz_is_initialized() noexcept -> bool {
    return static_cast<bool>(g_application);
}

auto application::shutdown() noexcept -> void {
    g_application.reset();
}

void application::parse_and_save_process_args(int argc, const char** argv) {
    args.clear();
    args.reserve(argc);
    for (int i = 0; i < argc; i++)
        args.push_back(argv[i]);

    struct option_spec {
        std::string_view name;
        bool             takes_value{false};
        bool             takes_second_value{false}; // only --headless-server sets this
        void             (*apply)(application&, std::string_view value, std::string_view value2);
    };

    // apply's lambdas are lexically defined inside this member function, so they already have
    // access to application's private members through the `app` parameter — same access-control
    // mechanism this table already relied on before (just widened from a path_config& parameter).
    static constexpr std::array option_specs{
        option_spec{"--path-assets",       true, false, [](application& app, std::string_view v, std::string_view) { app.paths.assets.emplace_back(v); }      },
        option_spec{"--path-shaders",      true, false, [](application& app, std::string_view v, std::string_view) { app.paths.shaders.emplace_back(v); }     },
        option_spec{"--path-logs",         true, false, [](application& app, std::string_view v, std::string_view) { app.paths.logs.emplace_back(v); }        },
        option_spec{"--path-config",       true, false, [](application& app, std::string_view v, std::string_view) { app.paths.config.emplace_back(v); }      },
        option_spec{"--path-saved-game",   true, false, [](application& app, std::string_view v, std::string_view) { app.paths.saved_game.emplace_back(v); }  },
        option_spec{"--load-game",         true, false, [](application& app, std::string_view v, std::string_view) { app.options.load_game_path = v; }        },
        option_spec{"--create-saved-game", true, false, [](application& app, std::string_view v, std::string_view) { app.options.create_saved_game_path = v; }},
        option_spec{"--multiplayer-join",  true, false, [](application& app, std::string_view v, std::string_view) {
             app.options.multiplayer_join_target = std::string(v);
         }                                                                                                                                                    },
        option_spec{"--headless-server",   true, true,  [](application& app, std::string_view v, std::string_view v2) {
             app.options.headless_server_port      = std::string(v);
             app.options.headless_server_save_path = v2;
         }                                                                                                                                                    },
    };

    paths   = {};
    options = {};
    for (int next = 1; next < argc; ++next) {
        std::string_view argument  = args[next];
        const auto       separator = argument.find('=');
        const auto       option    = argument.substr(0, separator);

        const option_spec* spec = nullptr;
        for (const auto& candidate : option_specs) {
            if (candidate.name == option) {
                spec = &candidate;
                break;
            }
        }
        if (spec == nullptr)
            throw engine_exception(engine_error_code::unknown_application_option, args[next]);

        std::string_view value;
        if (spec->takes_value) {
            if (separator != std::string_view::npos) {
                value = argument.substr(separator + 1);
            } else if (++next < argc) {
                value = args[next];
            }
            if (value.empty())
                throw engine_exception(engine_error_code::application_option_value_missing, std::string(option));
        } else if (separator != std::string_view::npos) {
            throw engine_exception(engine_error_code::application_option_value_unexpected, std::string(option));
        }

        std::string_view value2;
        if (spec->takes_second_value) {
            // The `=` form only ever supplies the first value — the second is always the next
            // bare token, same as every other value this parser consumes.
            if (++next >= argc || args[next].empty())
                throw engine_exception(engine_error_code::application_option_value_missing, std::string(option));
            value2 = args[next];
        }

        spec->apply(*this, value, value2);
    }

    paths.fill_default();
}

void application::run() {
    paths.fill_default();

    // Both the log and perf systems write per-thread files under the same logs directory (see
    // path_config::fill_default) — the one deliberate point of overlap between two otherwise
    // separate components. Must happen before anything else could plausibly log/record a zone.
    set_log_directory(paths.logs.front());
    set_perf_dump_directory(paths.logs.front());
    log_info("RetroDrive starting up (logs/perf directory: {})", paths.logs.front().string());

    const launch_mode mode = resolve_launch_mode(options);

    // These three never reach a window/renderer at all — resolved and exited right here.
    if (mode == launch_mode::create_saved_game) {
        // create_new_game only touches the filesystem and terrain_world's own bookkeeping (no
        // renderer/physics call in that path), so a bare, otherwise-unused game_state works fine
        // here — no window/GPU needed just to write a save's metadata.
        game_state state;
        create_new_game(*options.create_saved_game_path, state);
        log_info("Created saved game at {}", options.create_saved_game_path->string());
        return;
    }
    if (mode == launch_mode::multiplayer_join) {
        log_info("--multiplayer-join is not implemented yet ({}) - exiting.", *options.multiplayer_join_target);
        return;
    }
    if (mode == launch_mode::headless_server) {
        log_info(
            "--headless-server is not implemented yet (port {}, save {}) - exiting.",
            *options.headless_server_port,
            options.headless_server_save_path->string());
        return;
    }

    // Remaining cases (menu, load_game) both need a window/renderer/UI stack — menu mode renders
    // DOM content too, it just never runs a gameplay tick.
    rendered_window window;
    window.initialize(smoke_window_width, smoke_window_height, "RetroDrive - Smoke Test");

    input_state ui_input;
    install_input_state(window.native(), ui_input);
    const ui_action_map ui_actions = make_default_ui_action_map();

    renderer              engine;
    std::filesystem::path shader_dir;
    {
        // Resolve the shader source directory.
        for (const auto& candidate : paths.shaders) {
            if (std::filesystem::exists(candidate / "simple_object.vert.hlsl")) {
                shader_dir = candidate;
                break;
            }
        }

        if (shader_dir.empty())
            throw std::runtime_error("failed to find shader directory");
    }
    engine.initialize(window, shader_dir);

    render_scene scene;

    dom_render ui_renderer;
    {
        std::filesystem::path unifont_path;
        for (const auto& candidate : paths.assets) {
            if (std::filesystem::exists(candidate / "Unifont_Full_Map.png")) {
                unifont_path = candidate / "Unifont_Full_Map.png";
                break;
            }
        }
        if (unifont_path.empty())
            throw std::runtime_error("failed to find assets/Unifont_Full_Map.png");

        ui_renderer.initialize(engine, unifont_path);
    }

    // Resolved once, reused at every initialize_game_state call site below — mirrors the
    // unifont_path search just above.
    std::filesystem::path flat_textures_dir;
    for (const auto& candidate : paths.assets) {
        if (std::filesystem::exists(candidate / "flat-textures")) {
            flat_textures_dir = candidate / "flat-textures";
            break;
        }
    }
    if (flat_textures_dir.empty())
        throw std::runtime_error("failed to find assets/flat-textures");

    // In-game demo UI content: a small focusable/clickable panel with a wrapped text label —
    // unchanged from before this app gained a menu.
    dom_tree ui_tree;
    {
        // Root: no visible background, just an offset (top/left padding) so its content doesn't
        // sit flush against the window edge — screen pixel coordinates, origin top-left, +X
        // right, +Y down, matching pipeline_simple's screen_to_clip.
        dom_style root_style;
        root_style.padding_left = 20.0f;
        root_style.padding_top  = 20.0f;
        ui_tree.set_root(ui_tree.create_box(root_style));

        dom_style panel_style;
        panel_style.width_mode       = dom_size_mode::fixed;
        panel_style.width            = 340.0f;
        panel_style.padding_left     = 16.0f;
        panel_style.padding_right    = 16.0f;
        panel_style.padding_top      = 16.0f;
        panel_style.padding_bottom   = 16.0f;
        panel_style.background_color = {0.1f, 0.12f, 0.16f, 0.85f};
        panel_style.wz_focusable     = true;
        const handle_dom_node demo_panel = ui_tree.create_box(panel_style, ui_tree.root());

        dom_text_style label_text_style;
        label_text_style.glyph_height = 24.0f;
        // Fixed panel width (340px, minus padding) is narrow enough that this sentence wraps
        // across multiple lines — exercising word-wrap for real rather than just fitting on one.
        ui_tree.create_text(U"RetroDrive UI Test — click or Tab+Enter this panel", label_text_style, {}, demo_panel);

        if (dom_node* p_panel = ui_tree.get(demo_panel))
            p_panel->on_click = [] { fmt::print("UI: panel clicked!\n"); };
    }

    // Minecraft-F3-styled debug overlay, toggled on/off below — starts invisible (empty text, no
    // background) rather than being added/removed from the tree each toggle, so
    // dom_interaction_state's per-frame node handles never have to deal with these appearing and
    // disappearing. debug_panel/debug_text are mutated live every frame while visible (see
    // build_debug_text) rather than being rebuilt structurally, the same way any other frequently-
    // changing single value would be.
    constexpr glm::vec4  k_debug_panel_background{0.0f, 0.0f, 0.0f, 0.6f};
    const handle_dom_node debug_panel = [&] {
        dom_style style;
        style.width_mode     = dom_size_mode::fixed;
        style.width           = 420.0f;
        style.padding_left    = 8.0f;
        style.padding_right   = 8.0f;
        style.padding_top     = 8.0f;
        style.padding_bottom  = 8.0f;
        return ui_tree.create_box(style, ui_tree.root());
    }();
    const handle_dom_node debug_text = [&] {
        dom_text_style style;
        style.glyph_height = 16.0f;
        return ui_tree.create_text(U"", style, {}, debug_panel);
    }();
    bool wz_debug_overlay_visible = false;

    // Main menu content: New Game / Load Game / Multiplayer / Quit. New Game/Load Game both act
    // on the single default save slot (see k_default_save_slot) — there's no save-slot browsing UI
    // yet to pick a different one.
    menu_action pending_menu_action = menu_action::none;
    dom_tree    menu_tree;
    {
        dom_style root_style;
        root_style.padding_left = 20.0f;
        root_style.padding_top  = 20.0f;
        menu_tree.set_root(menu_tree.create_box(root_style));

        dom_style panel_style;
        panel_style.width_mode       = dom_size_mode::fixed;
        panel_style.width            = 260.0f;
        panel_style.padding_left     = 16.0f;
        panel_style.padding_right    = 16.0f;
        panel_style.padding_top      = 16.0f;
        panel_style.padding_bottom   = 16.0f;
        panel_style.stack_direction  = dom_stack_direction::column;
        panel_style.gap              = 8.0f;
        panel_style.background_color = {0.1f, 0.12f, 0.16f, 0.9f};
        const handle_dom_node panel  = menu_tree.create_box(panel_style, menu_tree.root());

        dom_text_style title_text_style;
        title_text_style.glyph_height = 24.0f;
        menu_tree.create_text(U"RetroDrive", title_text_style, {}, panel);

        dom_style button_style;
        button_style.padding_left     = 10.0f;
        button_style.padding_right    = 10.0f;
        button_style.padding_top      = 8.0f;
        button_style.padding_bottom   = 8.0f;
        button_style.background_color = {0.2f, 0.24f, 0.32f, 1.0f};
        button_style.wz_focusable     = true;

        dom_text_style button_text_style;
        button_text_style.glyph_height = 20.0f;

        const auto make_button = [&](std::u32string label) -> handle_dom_node {
            const handle_dom_node button = menu_tree.create_box(button_style, panel);
            menu_tree.create_text(std::move(label), button_text_style, {}, button);
            return button;
        };

        if (dom_node* p_button = menu_tree.get(make_button(U"New Game")))
            p_button->on_click = [&pending_menu_action] { pending_menu_action = menu_action::new_game; };
        if (dom_node* p_button = menu_tree.get(make_button(U"Load Game")))
            p_button->on_click = [&pending_menu_action] { pending_menu_action = menu_action::load_game; };
        if (dom_node* p_button = menu_tree.get(make_button(U"Multiplayer")))
            p_button->on_click = [&pending_menu_action] { pending_menu_action = menu_action::multiplayer; };
        // Quit ends the loop the same way an OS-level close request already does — no separate
        // "quit requested" flag for the loop condition to also check.
        if (dom_node* p_button = menu_tree.get(make_button(U"Quit")))
            p_button->on_click = [&window] { window.request_close(); };
    }

    // Shared across both trees: its update() already detects the active dom_tree* changing and
    // clears hover/press/focus safely (see its own class comment), so no second instance is needed.
    dom_interaction_state ui_interaction;

    app_mode                     mode_state = app_mode::main_menu;
    std::optional<game_state>   state;
    std::optional<client_state> client;

    if (mode == launch_mode::load_game) {
        state.emplace();
        initialize_game_state(*state, engine, flat_textures_dir);
        load_game(*options.load_game_path, *state);
        client.emplace();
        initialize_client_state(*client, *state);
        mode_state = app_mode::in_game;
    }

    auto  last_time   = smoke_clock::now();
    float accumulator = 0.0f;

    while (!window.wz_should_close()) {
        // Must run before poll_events() so callbacks firing during that poll populate this
        // frame's press/release edges rather than being cleared again before anything reads them
        // (see input_state::new_frame's own comment).
        ui_input.new_frame();
        rendered_window::poll_events();

        const auto  now         = smoke_clock::now();
        const float frame_time  = std::min(std::chrono::duration<float>(now - last_time).count(), smoke_max_frame_time);
        last_time               = now;
        accumulator            += frame_time;

        // UI reacts every render frame (not throttled to the fixed gameplay tick rate below) —
        // layout first (so hit-testing below sees this frame's computed_position/computed_size),
        // then interaction. Whichever tree is active for this mode is the only one touched.
        dom_tree& active_tree = mode_state == app_mode::main_menu ? menu_tree : ui_tree;

        // Must happen before layout_tree below, not after: layout_tree computes each text node's
        // word-wrap line boundaries from whatever dom_node::text holds *at that call* — updating
        // text afterward (as this used to, right before render_tick) renders this frame's fresh
        // text against line boundaries computed from last frame's text. Since the debug overlay's
        // text is rebuilt every frame with live values, its length shifts by a character or two
        // whenever a number's digit count changes, which intermittently misaligned a stale
        // boundary with the real '\n' position by exactly one character — the reported jitter
        // between the swallowed newline's placeholder glyph showing at the end of one line, the
        // start of the next, or (whenever the text length happened not to change) correctly not
        // at all.
        if (mode_state == app_mode::in_game) {
            if (ui_input.wz_key_pressed(GLFW_KEY_F3))
                wz_debug_overlay_visible = !wz_debug_overlay_visible;
            if (dom_node* p_debug_panel = ui_tree.get(debug_panel))
                p_debug_panel->style.background_color = wz_debug_overlay_visible ? k_debug_panel_background : glm::vec4{0.0f};
            if (dom_node* p_debug_text = ui_tree.get(debug_text))
                p_debug_text->text = wz_debug_overlay_visible ? build_debug_text(*client, *state, frame_time) : U"";
        }

        const VkExtent2D window_extent = window.extent();
        layout_tree(
            active_tree,
            active_tree.root(),
            glm::vec2{static_cast<float>(window_extent.width), static_cast<float>(window_extent.height)},
            ui_renderer.atlas());
        ui_interaction.update(active_tree, active_tree.root(), ui_input, ui_actions);

        if (mode_state == app_mode::main_menu) {
            if (pending_menu_action == menu_action::new_game || pending_menu_action == menu_action::load_game) {
                const bool wz_new_game = pending_menu_action == menu_action::new_game;
                try {
                    state.emplace();
                    initialize_game_state(*state, engine, flat_textures_dir);

                    const std::filesystem::path save_path = resolve_save_slot_path(paths, k_default_save_slot);
                    if (wz_new_game)
                        create_new_game(save_path, *state);
                    else
                        load_game(save_path, *state);

                    client.emplace();
                    initialize_client_state(*client, *state);

                    mode_state = app_mode::in_game;
                    // initialize_game_state above uploads assets, which takes real wall-clock
                    // time — reset the accumulator right at the transition so the first in-game
                    // frame doesn't try to "catch up" that whole span as a burst of fixed ticks.
                    last_time   = smoke_clock::now();
                    accumulator = 0.0f;
                } catch (const engine_exception& error) {
                    // Menu-click failures (e.g. "Load Game" with nothing saved yet) log and stay
                    // on the menu rather than crashing the process — unlike the CLI --load-game
                    // path, which intentionally keeps the harder propagate-and-exit-1 behavior.
                    log_error("Failed to {} game: {}", wz_new_game ? "start new" : "load", error.what());
                    state.reset();
                    client.reset();
                }
            } else if (pending_menu_action == menu_action::multiplayer) {
                log_info("Multiplayer is not implemented yet.");
            }
            pending_menu_action = menu_action::none;

            render_menu_frame(engine, scene, active_tree, ui_renderer);
        } else {
            while (accumulator >= smoke_fixed_dt) {
                gameplay_tick(*state, smoke_fixed_dt, background_thread_pool, client->camera.position);
                accumulator -= smoke_fixed_dt;
            }

            // Camera navigation is presentation-local (client_state), updated once per rendered
            // frame with real frame time — not per fixed gameplay tick, and never part of state.
            update_client_camera(*client, *state, ui_input, frame_time);

            // Permanent debug binding (terrain phase 2): carves a 2 m sphere of air centered on
            // the camera every time G is pressed — the exercise path for terraforming/edit-log
            // reflection until real tool/interaction gameplay exists.
            if (ui_input.wz_key_pressed(GLFW_KEY_G))
                state->terrain.set_cells_sphere(client->camera.position, 2.0, terrain_material::air);

            // Permanent debug binding: F4 cycles which grid-to-mesh conversion terrain uses (cube
            // faces vs the smooth marching-cubes/surface-nets mesher — see terrain_mesher.hpp),
            // F5 toggles overriding every terrain mesh's albedo with a color coding its LOD level
            // (see terrain_lod_debug_color). Both trigger a full remesh of every resident chunk —
            // see terrain_world::force_remesh_all — so the effect is visible within a few seconds,
            // not just on newly-streamed-in chunks.
            if (ui_input.wz_key_pressed(GLFW_KEY_F4)) {
                const terrain_mesher_kind next =
                    state->terrain.mesher_kind() == terrain_mesher_kind::cube ? terrain_mesher_kind::marching_cubes : terrain_mesher_kind::cube;
                state->terrain.set_mesher_kind(next);
            }
            if (ui_input.wz_key_pressed(GLFW_KEY_F5)) {
                const terrain_albedo_debug_mode next = state->terrain.albedo_debug_mode() == terrain_albedo_debug_mode::none
                                                            ? terrain_albedo_debug_mode::lod_level
                                                            : terrain_albedo_debug_mode::none;
                state->terrain.set_albedo_debug_mode(next);
            }

            // Permanent debug binding (terrain phase 4): fires a small visible projectile forward
            // from the camera on every T press — the exercise path for terrain collision (gravity
            // stays zero, so an initial velocity is how it reaches anything at all) until real
            // gameplay projectiles/tools exist. The shape must outlive every body created against
            // it; `static` keeps it alive for the rest of the process after first use, which is
            // fine here since it only backs this debug feature, never anything state/client own.
            if (ui_input.wz_key_pressed(GLFW_KEY_T) && state->has_physics()) {
                static const std::unique_ptr<btCollisionShape> debug_projectile_shape = make_cylinder_shape(0.25f, 0.25f);
                const glm::vec3                                   forward =
                    glm::normalize(glm::vec3{client->camera.target - client->camera.position});

                const handle_game_object projectile = state->object_registry.create();
                game_object*              p_projectile = state->object_registry.get(projectile);
                p_projectile->physics_body               = state->request_physics().create_rigid_body_world(
                    debug_projectile_shape.get(), 1.0f, client->camera.position, glm::quat{1.0f, 0.0f, 0.0f, 0.0f}, forward * 8.0f);

                rendered_object_primary object;
                object.simple_mesh.mesh           = state->debug_projectile_mesh;
                object.simple_mesh.mesh_state     = render_asset_state::ready;
                object.simple_pbr.material.handle = state->debug_projectile_material;
                object.simple_pbr.material.state  = render_asset_state::ready;
                p_projectile->render_primary       = scene.create_primary(object);
            }

            // Fraction of a gameplay tick still left in the accumulator — how far between the
            // last completed tick and the next one this render frame falls.
            const float alpha = accumulator / smoke_fixed_dt;
            render_tick(*state, *client, scene, engine, background_thread_pool, window, alpha, active_tree, ui_renderer);
        }
    }

    // Must happen before `state` is destroyed below/at function return — background_thread_pool
    // outlives state as an application member, so any task a future consumer submits that captures
    // a pointer into `state` needs to actually finish first. See thread_pool's own lifetime-ordering
    // comment; relying on ~thread_pool alone would run far too late (after application::shutdown(),
    // well after `state` is gone).
    background_thread_pool.shutdown();

    engine.wait_idle();

    log_info("RetroDrive shutting down");
    // Explicit dump on the main thread, in addition to the automatic one zone_ring's destructor
    // already does at thread exit — this one runs while the process is still definitely healthy,
    // rather than racing whatever else happens during static/thread_local teardown order at exit.
    zone_ring::instance().dump_to_json();
}
