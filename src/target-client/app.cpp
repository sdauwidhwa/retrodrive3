#include "app.hpp"
#include "exception.hpp"
#include "gameplay/client_state.hpp"
#include "gameplay/game_state.hpp"
#include "graphics/renderer.hpp"
#include "input/input_state.hpp"
#include "input/ui_action_map.hpp"
#include "log/log.hpp"
#include "network/owner_profile.hpp"
#include "network/session.hpp"
#include "perf/diagnostic_windows.hpp"
#include "perf/zone_marker.hpp"
#include "ui/dom_interaction.hpp"
#include "ui/dom_layout.hpp"
#include "ui/dom_node.hpp"
#include "ui/dom_render.hpp"
#include "ui/gameplay_asset_explorer.hpp"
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
constexpr float smoke_fixed_dt{k_tick_game_seconds};
constexpr float smoke_max_frame_time{0.25f};

// Fixed world seed for New Game until save creation picks/persists one. The procedural field is a
// deterministic function of this seed; save data only needs to add the sparse terraform commands.
constexpr std::uint64_t smoke_world_seed{0xC0FFEE1234ULL};

enum class app_mode : std::uint8_t { main_menu,
                                     in_game };

// Set by a menu button's on_click (captured by reference), checked once per frame — a small flag
// rather than a generic event bus, since there are exactly three buttons that need one (Quit is
// handled directly by its own on_click via rendered_window::request_close(), no flag needed).
enum class menu_action : std::uint8_t { none,
                                        new_game,
                                        load_game,
                                        multiplayer };

// Menu-mode's counterpart to render_tick: submits the UI tree and an otherwise-empty render_scene
// (no 3D camera math — there's nothing to project in 3D while on the menu).
auto render_menu_frame(graphics::renderer& engine, graphics::render_scene& scene, const dom_tree& ui_tree, const dom_render& ui_renderer, const ui_canvas* p_canvas, const dom_tree* p_overlay) -> void {
    ui_renderer.submit(ui_tree, ui_tree.root(), engine, scene, p_canvas, p_overlay);
    const graphics::render_submit_desc submit{.p_scene = &scene};
    engine.render_submit(submit);
}

// dom_node::text is UTF-32; every debug line below is plain ASCII (digits/letters/punctuation),
// which maps 1:1 onto the first 128 Unicode code points — a byte-for-byte widen is exact here,
// unlike the general UTF-8 decode a user-facing string would need.
auto to_u32string(std::string_view text) -> std::u32string {
    return std::u32string(text.begin(), text.end());
}

auto begin_perf_capture(perf_timeline& timeline) -> void {
    if (start_perf_capture()) {
        timeline.hide();
        log_info("global profiling started (F7 to stop)");
    } else
        log_info("profiling start ignored or failed (recording={})", active_perf_capture_id() != 0);
}

// Lightweight client-local debug readout.
auto build_debug_text(const client_state& client, const game_state& state, float frame_time) -> std::u32string {
    const glm::dvec3 position = client.camera.position;
    return to_u32string(fmt::format(
        "RetroDrive Debug (F3)\n"
        "FPS: {:.0f} ({:.1f} ms)\n"
        "XYZ: {:.2f} / {:.2f} / {:.2f}\n"
        "Facing: yaw {:.1f}  pitch {:.1f}\n"
        "Spectator speed: {:.2f} m/s\n"
        "Terrain chunks: {} cells per axis\n"
        "Server player: {}  Terrain revision: {}\n"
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
        client.player,
        state.terrain_world().edit_revision(),
        active_perf_capture_id() ? "recording" : "off"));
}

} // namespace

auto application::initialize(launch_configuration configuration) -> application& {
    if (g_application)
        throw std::logic_error("application is already initialized");

    g_application.reset(new application);
    g_application->paths   = std::move(configuration.paths);
    g_application->options = std::move(configuration.options);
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


void application::run() {
    std::optional<std::filesystem::path> slot = options.load_game_path;
    std::unique_ptr<net::server_session> loaded;
    if (slot)
        loaded = net::server_session::load_world(*slot);
    // Menu mode renders DOM content but does not run gameplay ticks.
    graphics::rendered_window window;
    window.initialize(smoke_window_width, smoke_window_height, "RetroDrive - Smoke Test");

    input_state ui_input;
    install_input_state(window.native(), ui_input);
    const ui_action_map ui_actions = make_default_ui_action_map();

    graphics::renderer    engine;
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

    graphics::render_scene scene;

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

    gameplay_asset_explorer explorer;
    dom_tree                ui_tree;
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
    const auto assets_button = ui_tree.create_box({
                                                      .width_mode       = dom_size_mode::fixed,
                                                      .width            = 234,
                                                      .padding_left     = 8,
                                                      .padding_top      = 5,
                                                      .padding_bottom   = 5,
                                                      .background_color = {0.12f, 0.19f, 0.25f, 0.95f},
                                                      .wz_focusable     = true
    },
                                                  ui_tree.root());
    ui_tree.create_text(U"Gameplay assets (F2)", {.glyph_height = 16}, {}, assets_button);
    ui_tree.get(assets_button)->on_click = [&explorer] { explorer.open = true; };
    const auto focus_help                = ui_tree.create_text(U"", {.glyph_height = 16}, {}, ui_tree.root());
    bool       wz_debug_overlay_visible  = false;

    // Main menu content: New Game / Load Game / Multiplayer / Quit. New Game/Load Game both act
    // on the single default save slot (see k_default_save_slot) — there's no save-slot browsing UI
    // yet to pick a different one.
    menu_action     pending_menu_action = menu_action::none;
    dom_tree        menu_tree;
    handle_dom_node menu_status;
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
        if (dom_node* p_button = menu_tree.get(make_button(U"Load latest game")))
            p_button->on_click = [&pending_menu_action] { pending_menu_action = menu_action::load_game; };
        if (dom_node* p_button = menu_tree.get(make_button(U"Multiplayer")))
            p_button->on_click = [&pending_menu_action] { pending_menu_action = menu_action::multiplayer; };
        // Quit ends the loop the same way an OS-level close request already does — no separate
        // "quit requested" flag for the loop condition to also check.
        if (dom_node* p_button = menu_tree.get(make_button(U"Quit")))
            p_button->on_click = [&window] { window.request_close(); };
        menu_status = menu_tree.create_text(U"", button_text_style, {}, panel);
    }

    // Shared across both trees: its update() already detects the active dom_tree* changing and
    // clears hover/press/focus safely (see its own class comment), so no second instance is needed.
    dom_interaction_state ui_interaction;
    perf_timeline         timeline;
    diagnostic_windows    diagnostics;

    app_mode                             mode_state = app_mode::main_menu;
    std::unique_ptr<net::client_session> session;
    game_state*                          state{}; // presentation reads only the replica owned by this connection
    std::optional<client_state>          client;

    const auto close_session = [&] {
        if (client) {
            close_client_vessels(*client, engine, scene);
            client->terrain_renderer.close(engine, scene);
            if (state) {
                release_client_terrain_interest(*client, *state);
            }
        }
        if (state)
            state->close();
        client.reset();
        state = nullptr;
        session.reset();
    };
    defer close_session_on_exit(close_session);

    const auto enter_session = [&] {
        while (!session->ready()) {
            graphics::rendered_window::poll_events();
            if (window.wz_should_close())
                return;
            session->pump(background_thread_pool);
            if (!session->ready())
                std::this_thread::sleep_for(std::chrono::milliseconds{1});
        }
        state = &session->state();
        client.emplace();
        initialize_client_state(*client, *state, session->player());
        mode_state = app_mode::in_game;
        log_info("connected as server player {}, {}-cell chunks", session->player(), terrain_system::k_chunk_size_in_cells);
    };
    if (loaded) {
        session = net::client_session::local(std::move(loaded));
        enter_session();
    } else if (options.multiplayer_join_target) {
        session = net::client_session::connect(*options.multiplayer_join_target, net::profile_for_server(paths.config.front(), *options.multiplayer_join_target));
        enter_session();
    }

    log_info("profiling: F6 records, F7 stops and opens the native timeline, F8 toggles the timeline");

    auto  last_time   = smoke_clock::now();
    float accumulator = 0.0f;
    auto  last_save   = smoke_clock::now();

    while (!window.wz_should_close()) {
        perf_execution_scope frame_execution(perf_execution_kind::frame);
        perf_zone_cpu        frame_zone("frame");
        // Must run before poll_events() so callbacks firing during that poll populate this
        // frame's press/release edges rather than being cleared again before anything reads them
        // (see input_state::new_frame's own comment).
        ui_input.new_frame();
        graphics::rendered_window::poll_events();

        // Global controls work in both modes. The open frame is clipped to start/stop boundaries.
        const bool pointer_over_diagnostics = timeline.wz_visible() && diagnostics.wz_pointer_over(ui_input.mouse_position());
        if (ui_input.wz_key_pressed(GLFW_KEY_F8))
            timeline.toggle();
        if (ui_input.wz_key_pressed(GLFW_KEY_F6))
            begin_perf_capture(timeline);
        if (ui_input.wz_key_pressed(GLFW_KEY_F7) && stop_and_log_perf_capture())
            timeline.show_latest();
        const VkExtent2D window_extent   = window.extent();
        // Input callbacks already convert cursor coordinates to framebuffer pixels.
        const auto       timeline_action = diagnostics.update(timeline, ui_input, {window_extent.width, window_extent.height}, ui_renderer.atlas(), ui_actions);
        if (timeline_action == perf_timeline::action::start_capture)
            begin_perf_capture(timeline);
        if (timeline_action == perf_timeline::action::stop_capture && stop_and_log_perf_capture())
            timeline.show_latest();
        const bool  timeline_consumed_input = pointer_over_diagnostics || diagnostics.wz_consumed_input();
        const auto* p_timeline_canvas       = timeline.wz_visible() ? &diagnostics.canvas() : nullptr;
        const auto* p_diagnostics_tree      = timeline.wz_visible() ? &diagnostics.tree() : nullptr;

        const auto  now         = smoke_clock::now();
        const float frame_time  = std::min(std::chrono::duration<float>(now - last_time).count(), smoke_max_frame_time);
        last_time               = now;
        accumulator            += frame_time;

        // UI reacts every render frame (not throttled to the fixed gameplay tick rate below) —
        // layout first (so hit-testing below sees this frame's computed_position/computed_size),
        // then interaction. Whichever tree is active for this mode is the only one touched.
        bool explorer_consumed_input = explorer.open;
        if (mode_state == app_mode::in_game) {
            session->pump(background_thread_pool);
            if (!timeline_consumed_input) {
                if (ui_input.wz_key_pressed(GLFW_KEY_F2))
                    explorer.open = !explorer.open;
                else if (explorer.open && ui_input.wz_key_pressed(GLFW_KEY_ESCAPE))
                    explorer.open = false;
            }
            if (explorer.open)
                explorer.prepare(state->allowed_control_modes, client->player, state->vessels(), client->focus, {window_extent.width, window_extent.height}, ui_interaction);
        }
        explorer_consumed_input |= explorer.open;
        dom_tree& active_tree    = mode_state == app_mode::main_menu ? menu_tree : (explorer.open ? explorer.tree : ui_tree);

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
            std::string controls;
            if (client->focus.mode == player_game_control_mode::pilot) {
                const auto shown = std::ranges::find(client->displayed_vessels, client->focus.vessel, &vessel_state::id);
                if (shown != client->displayed_vessels.end()) {
                    const auto engines = std::ranges::count(shown->group->parts, part_kind::main_engine, &structure_part::kind);
                    controls           = fmt::format("{} | {:.1f} m/s | {:.1f} deg/s spin\nF10 Leave pilot",
                                                     engines ? "Hold W for main thrust" : "No main engine installed. Open F2 and select Build.",
                                                     glm::length(shown->linear_velocity),
                                                     glm::degrees(glm::length(shown->angular_velocity)));
                }
            } else if (client->focus.mode == player_game_control_mode::build)
                controls = fmt::format("{} selected | 1 Frame   2 Main engine\nAim + click to weld | Shift centers on face | Delete removes aimed part\nHold R/F, Z/X, Q/E to rotate | 0 resets | RMB look + WASD move | F10 pilot",
                                       client->build_part == part_kind::frame ? "Frame" : "Main engine");
            else if (client->focus.mode == player_game_control_mode::rts)
                controls = "WASD pan | Wheel zoom";
            else if (client->focus.mode == player_game_control_mode::walker) {
                const auto shown = std::ranges::find(client->displayed_character_walkers, client->focus.character, &character_walker_state::id);
                if (shown != client->displayed_character_walkers.end())
                    controls = fmt::format("{} | {}\nRMB look | WASD {} | Space {} | F8 Leave",
                                           shown->carrier ? fmt::format("Carried by vessel {}", shown->carrier) : "Free",
                                           shown->grounded ? "Grounded" : "EVA",
                                           shown->grounded ? "walk" : "thrust",
                                           shown->grounded ? "jump" : "up, Ctrl down");
            } else if (client->focus == gameplay_focus{player_game_control_mode::spectator})
                controls = "RMB look | WASD move | Wheel speed | F9 Create vessel here | F8 Create character here";
            ui_tree.get(focus_help)->text = to_u32string(fmt::format("{}\n{}\n{}", focus_label(client->focus), controls + (slot ? "\nF11 Save game" : ""), client->build_status));
            if (!timeline_consumed_input && ui_input.wz_key_pressed(GLFW_KEY_F3))
                wz_debug_overlay_visible = !wz_debug_overlay_visible;
            if (!timeline_consumed_input && ui_input.wz_key_pressed(GLFW_KEY_F4)) {
                const bool enabled = client->terrain_renderer.toggle_lod_coloring();
                log_info("terrain LOD coloring {} (F4)", enabled ? "enabled" : "disabled");
            }
            if (!timeline_consumed_input && ui_input.wz_key_pressed(GLFW_KEY_F5)) {
                const graphics::terrain_render::terrain_mesh_algorithm algorithm = client->terrain_renderer.toggle_mesh_algorithm();
                log_info("terrain mesh algorithm switched to {} (F5)",
                         algorithm == graphics::terrain_render::terrain_mesh_algorithm::smooth ? "smooth" : "cubic");
            }
            if (dom_node* p_debug_panel = ui_tree.get(debug_panel))
                p_debug_panel->style.background_color = wz_debug_overlay_visible ? k_debug_panel_background : glm::vec4{0.0f};
            if (dom_node* p_debug_text = ui_tree.get(debug_text))
                p_debug_text->text = wz_debug_overlay_visible ? build_debug_text(*client, *state, frame_time) : U"";
        }

        layout_tree(active_tree, active_tree.root(), {window_extent.width, window_extent.height}, ui_renderer.atlas());
        if (!timeline_consumed_input)
            ui_interaction.update(active_tree, active_tree.root(), ui_input, ui_actions);
        else
            ui_interaction.reset(active_tree);
        if (&active_tree == &explorer.tree) {
            explorer.highlight_buttons();
            if (std::exchange(explorer.create_requested, false)) {
                request_vessel_creation(*client, *session);
                explorer.open = false;
            }
            if (std::exchange(explorer.create_character_requested, false)) {
                request_character_walker_creation(*client, *session);
                explorer.open = false;
            }
            if (const auto choice = std::exchange(explorer.selection, std::nullopt))
                if (select_gameplay_focus(*client, *state, *choice))
                    explorer.open = false;
        }
        explorer_consumed_input |= explorer.open;

        if (mode_state == app_mode::main_menu) {
            if (pending_menu_action == menu_action::new_game || pending_menu_action == menu_action::load_game) {
                try {
                    const auto&                          root = paths.saved_game.front();
                    std::filesystem::path                selected;
                    std::unique_ptr<net::server_session> authority;
                    if (pending_menu_action == menu_action::new_game) {
                        const auto stamp = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
                        selected         = root / fmt::format("world-{:020}", stamp);
                        authority        = net::server_session::create_world(selected, smoke_world_seed);
                    } else {
                        if (std::filesystem::is_directory(root)) {
                            for (const auto& entry : std::filesystem::directory_iterator(root)) {
                                if (entry.is_directory() && entry.path().filename().string().starts_with("world-") && entry.path() > selected)
                                    selected = entry.path();
                            }
                        }
                        if (selected.empty())
                            throw std::runtime_error("No saved games yet.");
                        authority = net::server_session::load_world(selected);
                    }
                    session = net::client_session::local(std::move(authority));
                    enter_session();
                    slot        = selected;
                    last_time   = smoke_clock::now();
                    accumulator = 0.0f;
                } catch (const std::exception& error) {
                    menu_tree.get(menu_status)->text = to_u32string(error.what());
                }
            } else if (pending_menu_action == menu_action::multiplayer) {
                menu_tree.get(menu_status)->text = U"Join using --multiplayer-join host:port.";
            }
            pending_menu_action = menu_action::none;

            render_menu_frame(engine, scene, active_tree, ui_renderer, p_timeline_canvas, p_diagnostics_tree);
        } else {
            // Camera navigation is presentation-local (client_state), updated once per rendered
            // frame with real frame time. Updating it before terrain attention keeps streaming on
            // this frame's viewpoint instead of trailing fast movement by one rendered frame.
            const bool gameplay_blocked = timeline_consumed_input || explorer_consumed_input;
            update_client_gameplay(*client, *state, *session, ui_input, frame_time, gameplay_blocked);
            const bool over_assets = dom_hit_test_detail::wz_contains(*ui_tree.get(assets_button), ui_input.mouse_position());
            update_vessel_builder(*client, *session, ui_input, {window_extent.width, window_extent.height}, frame_time, gameplay_blocked || over_assets || ui_input.wz_mouse_button_down(GLFW_MOUSE_BUTTON_RIGHT));
            update_client_terrain_interest(*client, *state);

            constexpr double terraform_radius = 3.0;
            constexpr double terraform_reach  = 8.0;
            const glm::dvec3 view_direction   = glm::normalize(client->camera.target - client->camera.position);
            const glm::dvec3 terraform_center = client->camera.position + view_direction * terraform_reach;
            const bool       terrain_input    = !gameplay_blocked && client->focus == gameplay_focus{player_game_control_mode::spectator} &&
                                                !dom_hit_test_detail::wz_contains(*ui_tree.get(assets_button), ui_input.mouse_position());
            if (terrain_input && ui_input.wz_mouse_button_pressed(GLFW_MOUSE_BUTTON_LEFT))
                session->submit(extract_terrain_command{.center = terraform_center, .radius = terraform_radius});
            if (terrain_input && ui_input.wz_mouse_button_pressed(GLFW_MOUSE_BUTTON_MIDDLE))
                session->submit(terraform_command{.center = terraform_center, .radius = terraform_radius, .operation = terrain_system::terraform_operation::add_solid});

            while (accumulator >= smoke_fixed_dt) {
                client->object_registry.snapshot_previous_transforms();
                session->tick_local();
                client_fixed_tick(*client, *state);
                accumulator -= smoke_fixed_dt;
            }

            session->pump(background_thread_pool);
            for (const auto& receipt : session->take_receipts())
                if (receipt.value.status != command_status::queued) {
                    if (std::holds_alternative<spawn_vessel_command>(receipt.submitted))
                        client->build_on_spawn = false;
                    if (std::holds_alternative<spawn_character_walker_command>(receipt.submitted))
                        client->walk_on_spawn = false;
                    if (!is_terrain_command(receipt.submitted))
                        client->build_status = vessel_status_text(receipt.value.status);
                    log_gameplay(log_level::error, "Command {} rejected (status {})", receipt.sequence, static_cast<int>(receipt.value.status));
                }
            for (const auto& result : session->take_results()) {
                if (result.status != command_status::applied) {
                    client->build_status = vessel_status_text(result.status);
                    if (!result.vessel && !result.character)
                        client->build_on_spawn = client->walk_on_spawn = false;
                    log_gameplay(log_level::error, "Command {} failed (status {})", result.id, static_cast<int>(result.status));
                    continue;
                }
                if (result.vessel || result.character)
                    continue; // Continuous controls have no per-frame log output.
                if (result.extraction)
                    log_gameplay(log_level::message, "Terrain extraction {} applied on tick {}: {:.2f} m^3", result.edit, result.tick, result.extraction->estimated_removed_volume_m3);
                else
                    log_gameplay(log_level::message, "Terrain edit {} applied on tick {}", result.edit, result.tick);
            }

            if (slot && (now - last_save >= std::chrono::seconds{15} ||
                         (!gameplay_blocked && ui_input.wz_key_pressed(GLFW_KEY_F11)))) {
                try {
                    session->save_local(*slot);
                    if (ui_input.wz_key_pressed(GLFW_KEY_F11))
                        client->build_status = "Game saved.";
                } catch (const std::exception& error) {
                    client->build_status = error.what();
                    log_error("save failed: {}", error.what());
                }
                last_save = now;
            }

            // Fraction of a gameplay tick still left in the accumulator — how far between the
            // last completed tick and the next one this render frame falls.
            const float alpha = accumulator / smoke_fixed_dt;
            update_terrain_loading(*state, background_thread_pool);
            render_tick(*state, *client, scene, engine, window, background_thread_pool, alpha, active_tree, ui_renderer, p_timeline_canvas, p_diagnostics_tree);
        }
    }

    if (slot && session && session->ready())
        session->save_local(*slot);
    close_session();

    engine.wait_idle();

    log_info("RetroDrive shutting down");
}
