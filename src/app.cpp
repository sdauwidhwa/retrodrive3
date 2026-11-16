#include "app.hpp"
#include "exception.hpp"
#include "gameplay/client_state.hpp"
#include "gameplay/game_state.hpp"
#include "graphics/renderer.hpp"
#include "input/input_state.hpp"
#include "input/ui_action_map.hpp"
#include "log/log.hpp"
#include "log/log_sink.hpp"
#include "perf/timeline.hpp"
#include "perf/zone_marker.hpp"
#include "ui/dom_interaction.hpp"
#include "ui/dom_layout.hpp"
#include "ui/dom_node.hpp"
#include "ui/dom_render.hpp"
#include "utils/defer.hpp"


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

// Fixed world seed for New Game until save creation picks/persists one. The procedural field is a
// deterministic function of this seed; save data only needs to add the sparse terraform commands.
constexpr std::uint64_t smoke_world_seed{0xC0FFEE1234ULL};

enum class app_mode : std::uint8_t { main_menu,
                                     in_game };

// What a CLI invocation resolved to — distinct from app_mode, since three of these five
// possibilities (create_saved_game, multiplayer_join, headless_server) never reach the main loop
// at all; they're handled and exited before any window/renderer exists.
enum class launch_mode : std::uint8_t { menu,
                                        load_game,
                                        create_saved_game,
                                        multiplayer_join,
                                        headless_server };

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
enum class menu_action : std::uint8_t { none,
                                        new_game,
                                        load_game,
                                        multiplayer };

// Menu-mode's counterpart to render_tick: submits the UI tree and an otherwise-empty render_scene
// (no 3D camera math — there's nothing to project in 3D while on the menu).
auto render_menu_frame(renderer& engine, render_scene& scene, const dom_tree& ui_tree, const dom_render& ui_renderer, const ui_canvas* p_canvas = nullptr) -> void {
    ui_renderer.submit(ui_tree, ui_tree.root(), engine.begin_frame_uploads(), scene, p_canvas);
    const render_submit_desc submit{.p_scene = &scene};
    engine.render_submit(submit);
}

// dom_node::text is UTF-32; every debug line below is plain ASCII (digits/letters/punctuation),
// which maps 1:1 onto the first 128 Unicode code points — a byte-for-byte widen is exact here,
// unlike the general UTF-8 decode a user-facing string would need.
auto to_u32string(std::string_view text) -> std::u32string {
    return std::u32string(text.begin(), text.end());
}

auto finish_perf_capture() -> bool {
    const auto result = stop_perf_capture();
    if (!result.was_running)
        return false;
    if (result.success)
        log_info("profiling stopped: {} events, {} dropped; timeline: {}; accumulated table: {}; per-thread table: {}",
                 result.event_count,
                 result.dropped_events,
                 result.trace_path.string(),
                 result.table_path.string(),
                 result.thread_table_path.string());
    else
        log_info("profiling stopped, but writing the capture failed");
    return true;
}

auto begin_perf_capture(perf_timeline& timeline) -> void {
    if (start_perf_capture()) {
        timeline.hide();
        log_info("global profiling started (F7 to stop)");
    } else
        log_info("profiling start ignored or failed (recording={})", active_perf_capture_id() != 0);
}

// Lightweight client-local debug readout.
auto build_debug_text(const client_state& client, float frame_time) -> std::u32string {
    const glm::dvec3 position = client.camera.position;
    return to_u32string(fmt::format(
        "RetroDrive Debug (F3)\n"
        "FPS: {:.0f} ({:.1f} ms)\n"
        "XYZ: {:.2f} / {:.2f} / {:.2f}\n"
        "Facing: yaw {:.1f}  pitch {:.1f}\n"
        "Spectator speed: {:.2f} m/s\n"
        "Terrain chunks: {} cells per axis\n"
        "Profiling: {} (F6 start / F7 stop / F8 timeline)",
        frame_time > 0.0f ? 1.0f / frame_time : 0.0f,
        frame_time * 1000.0f,
        position.x,
        position.y,
        position.z,
        glm::degrees(client.camera_yaw),
        glm::degrees(client.camera_pitch),
        client.spectator_move_speed,
        terrain_system::k_chunk_size_in_cells,
        active_perf_capture_id() ? "recording" : "off"));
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
                    }                                         },
        option_spec{"--headless-server",   true, true,  [](application& app, std::string_view v, std::string_view v2) {
                        app.options.headless_server_port      = std::string(v);
                        app.options.headless_server_save_path = v2;
                    }                                         },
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

    if (mode == launch_mode::create_saved_game || mode == launch_mode::load_game) {
        const auto& path = mode == launch_mode::create_saved_game ? *options.create_saved_game_path : *options.load_game_path;
        log_info("{} is not implemented yet ({}) - exiting.", mode == launch_mode::create_saved_game ? "--create-saved-game" : "--load-game", path.string());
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

    // Menu mode renders DOM content but does not run gameplay ticks.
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
    }

    // Minecraft-F3-styled debug overlay, toggled on/off below — starts invisible (empty text, no
    // background) rather than being added/removed from the tree each toggle, so
    // dom_interaction_state's per-frame node handles never have to deal with these appearing and
    // disappearing. debug_panel/debug_text are mutated live every frame while visible (see
    // build_debug_text) rather than being rebuilt structurally, the same way any other frequently-
    // changing single value would be.
    constexpr glm::vec4   k_debug_panel_background{0.0f, 0.0f, 0.0f, 0.6f};
    const handle_dom_node debug_panel = [&] {
        dom_style style;
        style.width_mode     = dom_size_mode::fixed;
        style.width          = 600.0f;
        style.padding_left   = 8.0f;
        style.padding_right  = 8.0f;
        style.padding_top    = 8.0f;
        style.padding_bottom = 8.0f;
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
    perf_timeline         timeline;

    app_mode                    mode_state = app_mode::main_menu;
    std::optional<game_state>   state;
    std::optional<client_state> client;

    // Tasks reference game-owned chunks and this client's mesh manager. Join them before either
    // state unwinds, including when a render or loading update throws. shutdown() is idempotent;
    // the normal exit also joins before waiting for the GPU below.
    defer shutdown_background_work([&] {
        background_thread_pool.shutdown();
        finish_perf_capture();
    });

    set_perf_thread_name("main");
    log_info("profiling: F6 records, F7 stops and opens the native timeline, F8 toggles the timeline");

    auto  last_time   = smoke_clock::now();
    float accumulator = 0.0f;

    while (!window.wz_should_close()) {
        perf_execution_scope frame_execution(perf_execution_kind::frame);
        perf_zone_cpu        frame_zone("frame");
        // Must run before poll_events() so callbacks firing during that poll populate this
        // frame's press/release edges rather than being cleared again before anything reads them
        // (see input_state::new_frame's own comment).
        ui_input.new_frame();
        rendered_window::poll_events();

        // Global controls work in both modes. The open frame is clipped to start/stop boundaries.
        bool timeline_consumed_input = timeline.wz_visible();
        if (ui_input.wz_key_pressed(GLFW_KEY_F8))
            timeline.toggle();
        if (ui_input.wz_key_pressed(GLFW_KEY_F6))
            begin_perf_capture(timeline);
        if (ui_input.wz_key_pressed(GLFW_KEY_F7) && finish_perf_capture())
            timeline.show_latest();
        timeline_consumed_input         |= timeline.wz_visible();
        const VkExtent2D window_extent   = window.extent();
        input_state      timeline_input  = ui_input;
        int              window_width = 0, window_height = 0;
        glfwGetWindowSize(window.native(), &window_width, &window_height);
        if (window_width > 0 && window_height > 0)
            timeline_input.set_mouse_position(ui_input.mouse_position() * glm::vec2{
                                                                              static_cast<float>(window_extent.width) / window_width,
                                                                              static_cast<float>(window_extent.height) / window_height});
        const auto timeline_action = timeline.update(timeline_input, {window_extent.width, window_extent.height});
        if (timeline_action == perf_timeline::action::start_capture)
            begin_perf_capture(timeline);
        if (timeline_action == perf_timeline::action::stop_capture && finish_perf_capture())
            timeline.show_latest();
        timeline_consumed_input       |= timeline.wz_visible() || timeline_action != perf_timeline::action::none;
        const auto* p_timeline_canvas  = timeline.wz_visible() ? &timeline.canvas() : nullptr;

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
            if (!timeline_consumed_input && ui_input.wz_key_pressed(GLFW_KEY_F3))
                wz_debug_overlay_visible = !wz_debug_overlay_visible;
            if (!timeline_consumed_input && ui_input.wz_key_pressed(GLFW_KEY_F4)) {
                const bool enabled = client->terrain_renderer.toggle_lod_coloring();
                log_info("terrain LOD coloring {} (F4)", enabled ? "enabled" : "disabled");
            }
            if (!timeline_consumed_input && ui_input.wz_key_pressed(GLFW_KEY_F5)) {
                const terrain_render::terrain_mesh_algorithm algorithm = client->terrain_renderer.toggle_mesh_algorithm();
                log_info("terrain mesh algorithm switched to {} (F5)",
                         algorithm == terrain_render::terrain_mesh_algorithm::smooth ? "smooth" : "cubic");
            }
            if (dom_node* p_debug_panel = ui_tree.get(debug_panel))
                p_debug_panel->style.background_color = wz_debug_overlay_visible ? k_debug_panel_background : glm::vec4{0.0f};
            if (dom_node* p_debug_text = ui_tree.get(debug_text))
                p_debug_text->text = wz_debug_overlay_visible ? build_debug_text(*client, frame_time) : U"";
        }

        if (!timeline.wz_visible()) {
            layout_tree(
                active_tree,
                active_tree.root(),
                glm::vec2{static_cast<float>(window_extent.width), static_cast<float>(window_extent.height)},
                ui_renderer.atlas());
        }
        if (!timeline_consumed_input)
            ui_interaction.update(active_tree, active_tree.root(), ui_input, ui_actions);
        else
            ui_interaction.reset(active_tree);

        if (mode_state == app_mode::main_menu) {
            if (pending_menu_action == menu_action::new_game) {
                state.emplace(smoke_world_seed);
                client.emplace();
                initialize_client_state(*client, *state);
                mode_state  = app_mode::in_game;
                last_time   = smoke_clock::now();
                accumulator = 0.0f;
            } else if (pending_menu_action == menu_action::load_game) {
                log_info("Load Game is not implemented yet.");
            } else if (pending_menu_action == menu_action::multiplayer) {
                log_info("Multiplayer is not implemented yet.");
            }
            pending_menu_action = menu_action::none;

            render_menu_frame(engine, scene, active_tree, ui_renderer, p_timeline_canvas);
        } else {
            // Camera navigation is presentation-local (client_state), updated once per rendered
            // frame with real frame time. Updating it before terrain attention keeps streaming on
            // this frame's viewpoint instead of trailing fast movement by one rendered frame.
            if (!timeline_consumed_input)
                update_client_camera(*client, *state, ui_input, frame_time);
            else
                client->previous_mouse_position = ui_input.mouse_position();
            update_client_terrain_interest(*client, *state);

            constexpr double terraform_radius = 3.0;
            constexpr double terraform_reach  = 8.0;
            const glm::dvec3 view_direction   = glm::normalize(client->camera.target - client->camera.position);
            const glm::dvec3 terraform_center = client->camera.position + view_direction * terraform_reach;
            if (!timeline_consumed_input && ui_input.wz_mouse_button_pressed(GLFW_MOUSE_BUTTON_LEFT)) {
                const terrain_system::terrain_extraction_result extraction =
                    state->terrain_world.extract_sphere(terraform_center, terraform_radius);
                log_info("terrain extraction {} removed approximately {:.2f} m^3 "
                         "(sample spacing {:.3f}m, {} brush samples)",
                         extraction.edit_id,
                         extraction.estimated_removed_volume_m3,
                         extraction.sample_spacing_meters,
                         extraction.samples_inside_brush);
            }
            if (!timeline_consumed_input && ui_input.wz_mouse_button_pressed(GLFW_MOUSE_BUTTON_MIDDLE)) {
                const terrain_system::terrain_edit_id edit = state->terrain_world.terraform_sphere(
                    terraform_center,
                    terraform_radius,
                    terrain_system::terraform_operation::add_solid);
                log_info("terrain deposit {} added a sphere at ({:.2f}, {:.2f}, {:.2f})",
                         edit,
                         terraform_center.x,
                         terraform_center.y,
                         terraform_center.z);
            }

            while (accumulator >= smoke_fixed_dt) {
                gameplay_tick(*state, smoke_fixed_dt);
                accumulator -= smoke_fixed_dt;
            }

            // Fraction of a gameplay tick still left in the accumulator — how far between the
            // last completed tick and the next one this render frame falls.
            const float alpha = accumulator / smoke_fixed_dt;
            update_terrain_loading(*state, background_thread_pool);
            render_tick(*state, *client, scene, engine, window, background_thread_pool, alpha, active_tree, ui_renderer, p_timeline_canvas);
        }
    }

    // Must happen before `state` is destroyed below/at function return — background_thread_pool
    // outlives state as an application member, so any task a future consumer submits that captures
    // a pointer into `state` needs to actually finish first. See thread_pool's own lifetime-ordering
    // comment; relying on ~thread_pool alone would run far too late (after application::shutdown(),
    // well after `state` is gone).
    background_thread_pool.shutdown();
    finish_perf_capture();
    if (client && state)
        release_client_terrain_interest(*client, *state);

    engine.wait_idle();

    log_info("RetroDrive shutting down");
}
