#include "app.hpp"
#include "exception.hpp"
#include "gameplay/biome.hpp"
#include "gameplay/client_state.hpp"
#include "gameplay/game_content.hpp"
#include "gameplay/game_state.hpp"
#include "gameplay/orientation.hpp"
#include "gameplay/wind.hpp"
#include "graphics/graphics_settings.hpp"
#include "graphics/renderer.hpp"
#include "input/controls.hpp"
#include "input/keymap_file.hpp"
#include "log/log.hpp"
#include "network/client_auth.hpp"
#include "network/session.hpp"
#include "perf/diagnostic_windows.hpp"
#include "perf/zone_marker.hpp"
#include "render_thread.hpp"
#include "ui/build_window.hpp"
#include "ui/chat_window.hpp"
#include "ui/dom_interaction.hpp"
#include "ui/dom_layout.hpp"
#include "ui/dom_node.hpp"
#include "ui/dom_render.hpp"
#include "ui/dom_tooltip_host.hpp"
#include "ui/dom_widgets.hpp"
#include "ui/factions_window.hpp"
#include "ui/gameplay_asset_explorer.hpp"
#include "ui/gameplay_tooltips.hpp"
#include "ui/inspector_window.hpp"
#include "ui/interaction_panel.hpp"
#include "ui/inventory_window.hpp"
#include "ui/marker_overlay.hpp"
#include "ui/menu_screen.hpp"
#include "ui/quick_bar.hpp"
#include "utils/defer.hpp"
#include <fmt/ranges.h>
#include <ranges>


namespace {

using frame_clock = std::chrono::steady_clock;

std::unique_ptr<application> g_application;

constexpr std::uint32_t k_window_width{1280};
constexpr std::uint32_t k_window_height{720};

// A local authority ticks at its world's tick rate, decoupled from the frame rate. k_max_frame_time
// caps the real time one pass feeds the accumulator, so a stall such as a debugger pause cannot force
// a burst of catch-up ticks that takes longer still.
constexpr float k_max_frame_time{0.25f};

enum class app_mode : std::uint8_t { main_menu,
                                     in_game };

auto begin_perf_capture(perf_timeline& timeline, const input::controls& keys) -> void {
    if (start_perf_capture()) {
        timeline.hide();
        log_info("global profiling started ({} to stop)", keys.keys_text(input::act::perf_stop));
    } else
        log_info("profiling start ignored or failed (recording={})", active_perf_capture_id() != 0);
}

struct unit_motion_reading {
    glm::vec3 velocity{};
    glm::vec3 gravity{};
    double    air_density{};
    float     wind{};
};
// Against the carrier's body and in the gravity it gives while carried; against the world and in
// the terrain's gravity otherwise.
auto unit_motion(const client_state& client, const game_state& state, glm::dvec3 position, glm::vec3 velocity, vessel_id carrier, uint32_t carrier_body, std::optional<glm::vec3> carried_gravity) -> unit_motion_reading {
    const auto          environment = terrain_system::environment_at(state.terrain_world().seed(), position);
    unit_motion_reading out{.velocity = velocity, .gravity = glm::vec3{environment.gravity}, .air_density = environment.air_density, .wind = glm::length(wind_at(state.terrain_world().seed(), position, environment))};
    if (const auto found = std::ranges::find(client.displayed_vessels, carrier, &vessel_state::id); carrier && found != client.displayed_vessels.end() && carrier_body <= found->bodies.size()) {
        const auto [linear, angular]  = carrier_body ? std::pair{found->bodies[carrier_body - 1].linear_velocity, found->bodies[carrier_body - 1].angular_velocity} : std::pair{found->linear_velocity, found->angular_velocity};
        out.velocity                 -= linear + glm::cross(angular, glm::vec3{position - vessel_body_frame(*found, carrier_body).first});
        if (carried_gravity)
            out.gravity = *carried_gravity;
    }
    return out;
}

// Speed, vertical speed where gravity holds, the gravity felt and the air and wind outside.
auto unit_readout(const unit_motion_reading& motion) -> std::string {
    const auto& [velocity, gravity, air_density, wind] = motion;
    const float strength                               = glm::length(gravity);
    const float alignment                              = gravity_alignment(gravity);
    auto        text                                   = fmt::format("{:.1f} m/s", glm::length(velocity));
    if (alignment > 0)
        text += fmt::format(", vertical {:+.1f} m/s", glm::dot(velocity, -gravity / strength));
    if (alignment >= 1)
        text += fmt::format(" | Gravity {:.2f} m/s2", strength);
    else if (alignment > 0)
        text += fmt::format(" | Weak gravity {:.2f} m/s2", strength);
    else
        text += strength >= 0.01f ? fmt::format(" | Zero gravity ({:.2f} m/s2)", strength) : std::string{" | Zero gravity"};
    return text + fmt::format(" | Air {:.2f} kg/m3, wind {:.1f} m/s", air_density, wind);
}

// The nearest trees in the camera's tree cell and the 26 around it, placed on first use.
auto describe_nearby_trees(const game_state& state, glm::dvec3 position) -> std::vector<debug_table_row> {
    std::vector<std::shared_ptr<const std::vector<tree>>> cells;
    std::vector<const tree*>                              nearby;
    const auto                                            center = tree_cell_of(position);
    for (int64_t z = -1; z <= 1; ++z)
        for (int64_t y = -1; y <= 1; ++y)
            for (int64_t x = -1; x <= 1; ++x)
                for (const auto& value : *cells.emplace_back(state.trees_in_cell({center.x + x, center.y + y, center.z + z})))
                    nearby.push_back(&value);
    std::ranges::sort(nearby, {}, [&](const tree* p_tree) { return glm::distance(p_tree->base, position); });
    std::vector<debug_table_row> rows{
        {.label = "Trees", .values = {"at m", "height m", "trunk m"}, .note = fmt::format("{} in the 27 cells around", nearby.size()), .wz_header = true}
    };
    for (size_t i = 0; i < std::min<size_t>(nearby.size(), 4); ++i)
        rows.push_back({
            .label  = tree_species_of(nearby[i]->species).name,
            .values = {fmt::format("{:.0f}", glm::distance(nearby[i]->base, position)), fmt::format("{:.1f}", nearby[i]->height), fmt::format("{:.2f}", nearby[i]->trunk_radius)}
        });
    return rows;
}

auto build_debug_rows(const client_state& client, const game_state& state, float frame_time, const input::controls& keys) -> std::vector<debug_table_row> {
    using input::act;
    const glm::dvec3             position      = client.camera.position;
    const auto                   seed          = state.terrain_world().seed();
    const auto                   environment   = terrain_system::environment_at(seed, position);
    const auto                   down          = glm::length(environment.gravity) > 0 ? glm::normalize(environment.gravity) : glm::dvec3{};
    const auto                   forward       = client.camera_view * glm::vec3{0, 0, 1};
    const double                 depth         = biome_depth(seed, position);
    const auto                   climate       = biome_climate_at(seed, position, depth);
    const auto                   number        = [](double value, int decimals) { return fmt::format("{:.{}f}", value, decimals); };
    const auto                   signed_number = [](double value, int decimals) { return fmt::format("{:+.{}f}", value, decimals); };
    std::vector<debug_table_row> rows{
        {.label = "RetroDrive debug", .note = fmt::format("{} hides", keys.keys_text(act::game_debug)), .wz_header = true},
        {.label = "Frame", .values = {number(frame_time > 0.0f ? 1.0f / frame_time : 0.0f, 0), number(frame_time * 1000.0f, 1)}, .note = "fps, ms"},
        {.label = "Spectator speed", .values = {number(client.spectator_move_speed, 2)}, .note = "m/s"},
        {.label = "Server player", .values = {fmt::format("{}", client.player)}},
        {.label = "Terrain revision", .values = {fmt::format("{}", state.terrain_world().edit_revision())}, .note = fmt::format("{}-cell chunks", terrain_system::k_chunk_size_in_cells)},
        {.label = "Carry", .note = std::array{"deferred reaction", "resting reaction"}[std::to_underlying(state.carry)]},
        {.label = "Profiling", .note = fmt::format("{} ({} start, {} stop, {} timeline)", active_perf_capture_id() ? "recording" : "off", keys.keys_text(act::perf_record), keys.keys_text(act::perf_stop), keys.keys_text(act::perf_timeline))},
        {.label = "Camera", .values = {"x", "y", "z", "yaw", "pitch"}, .wz_header = true},
        {.label = "Position m", .values = {number(position.x, 2), number(position.y, 2), number(position.z, 2)}},
        {.label = "Facing deg", .values = {"", "", "", number(glm::degrees(std::atan2(forward.x, forward.z)), 1), number(glm::degrees(std::asin(std::clamp(forward.y, -1.0f, 1.0f))), 1)}},
        {.label = "Gravity toward", .values = {signed_number(down.x, 2), signed_number(down.y, 2), signed_number(down.z, 2)}, .note = fmt::format("{:.2f} m/s2", glm::length(environment.gravity))},
        {.label = "Environment", .values = {"alt m", "kPa", "C", "kg/m3", "blurred"}, .wz_header = true},
        {.label = "Air", .values = {signed_number(environment.altitude, 0), number(environment.pressure / 1000, 2), number(environment.temperature - 273.15, 1), number(environment.air_density, 3), number(environment.blurred_density, 3)}},
        {.label = "Biome climate", .values = {"K", "C", "humidity", "depth m", "elev m"}, .wz_header = true},
        {.label = "Here", .values = {number(climate.temperature, 2), number(climate.temperature - 273.15, 1), number(climate.humidity, 3), signed_number(depth, 0), signed_number(biome_elevation(seed, position), 0)}, .note = biome_of(biome_at(seed, position, depth)).name},
    };
    if (const auto walker = std::ranges::find(client.displayed_character_walkers, client.focus.character, &character_walker_state::id); client.focus.character && walker != client.displayed_character_walkers.end())
        rows.push_back({.label = "Character states", .note = fmt::format("{}", fmt::join(character_action_state_leaves(walker->action_states) | std::views::transform([](character_action_state value) { return game_content().character_action_states[value.value].name; }), " + "))});
    std::ranges::move(terrain_system::describe_generation(seed, position), std::back_inserter(rows));
    std::ranges::move(describe_nearby_deposits(client), std::back_inserter(rows));
    std::ranges::move(describe_nearby_trees(state, position), std::back_inserter(rows));
    return rows;
}

// The debug panel as a spreadsheet: a label column, value columns with numbers right-aligned so
// their decimals line up, then a note. Cells are rebuilt only when the shape of the rows changes.
class debug_table_view {
public:
    static constexpr float k_label_width = 136, k_value_width = 72;

    auto show(dom_tree& tree, handle_dom_node table, const std::vector<debug_table_row>& rows) -> void {
        std::vector<std::tuple<size_t, bool, bool>> shape;
        for (const auto& row : rows)
            shape.emplace_back(row.values.size(), !row.note.empty(), row.wz_header);
        if (shape != m_shape) {
            dom_clear_children(tree, table);
            m_texts.clear();
            for (size_t r = 0; r < rows.size(); ++r)
                build_row(tree, table, rows[r], r > 0);
            m_shape = std::move(shape);
        }
        size_t     next = 0;
        const auto set  = [&](const std::string& value) {
            if (dom_node* p_text = tree.get(m_texts[next++]))
                p_text->text = to_u32string(value);
        };
        for (const auto& row : rows) {
            set(row.label);
            for (const auto& value : row.values)
                set(value);
            if (!row.note.empty())
                set(row.note);
        }
    }

private:
    auto build_row(dom_tree& tree, handle_dom_node table, const debug_table_row& row, bool wz_spaced) -> void {
        const auto color = row.wz_header ? ui_theme::k_text_muted : ui_theme::k_text;
        const auto line  = dom_row(tree, table, {.padding_top = row.wz_header && wz_spaced ? ui_theme::k_gap : 0.0f});
        m_texts.push_back(tree.create_text(U"", {.color = color}, {}, tree.create_box({.width_mode = dom_size_mode::fixed, .width = k_label_width, .flex_shrink = 0}, line)));
        for (size_t i = 0; i < row.values.size(); ++i) {
            const auto cell = tree.create_box({.width_mode = dom_size_mode::fixed, .width = k_value_width, .stack_direction = dom_stack_direction::row, .flex_shrink = 0}, line);
            tree.create_box({.flex_grow = 1}, cell);
            m_texts.push_back(tree.create_text(U"", {.color = color}, {}, tree.create_box(dom_fit(), cell)));
        }
        if (!row.note.empty())
            m_texts.push_back(tree.create_text(U"", {.color = ui_theme::k_text_muted}, {}, tree.create_box(dom_fit(), line)));
    }

    std::vector<std::tuple<size_t, bool, bool>> m_shape;
    std::vector<handle_dom_node>                m_texts;
};

// What WASD drives and which tools the view offers. A free camera takes WASD from the character;
// the orbit at a helm leaves the seat its keys.
auto mode_scopes(const client_state& client) -> std::vector<input::scope_id> {
    using enum input::scope_id;
    switch (client.focus.mode) {
    case player_game_control_mode::spectator:
        return {camera_free, client.wz_building ? mode_build : mode_spectator};
    case player_game_control_mode::walker: {
        if (wz_camera_detached(client) && !client.camera_orbit_vessel)
            return client.wz_building ? std::vector{camera_free, mode_build} : std::vector{camera_free};
        const auto walker = std::ranges::find(client.displayed_character_walkers, client.focus.character, &character_walker_state::id);
        if (client.camera_orbit_vessel)
            return {mode_walker, walker_tools, mode_seat, view_orbit};
        if (walker != client.displayed_character_walkers.end() && walker->seat_vessel)
            return {mode_walker, walker_tools, mode_seat};
        if (client.wz_building)
            return {mode_walker, mode_build};
        return {mode_walker, walker_tools, walker_hands};
    }
    default:
        return {game_view};
    }
}
} // namespace

auto application::initialize(launch_configuration configuration) -> application& {
    if (g_application)
        throw std::logic_error("application is already initialized");

    g_application.reset(new application);
    g_application->paths   = std::move(configuration.paths);
    g_application->command = std::move(configuration.command);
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
    std::optional<std::filesystem::path> slot;
    if (const auto* load = std::get_if<launch_load_game>(&command))
        slot = load->directory;
    std::unique_ptr<net::server_session> loaded;
    if (slot)
        loaded = net::server_session::load_world(*slot);
    // Menu mode renders DOM content but does not run gameplay ticks.
    graphics::rendered_window window;
    window.initialize(k_window_width, k_window_height, "RetroDrive");

    using input::act;
    std::vector<std::string> keymap_problems;
    input::keymap            keymap_settings;
    const auto               keymap_file = paths.config.front() / "keymap.json";
    try {
        keymap_settings = input::keymap_load(keymap_file, keymap_problems);
    } catch (const std::exception& error) {
        keymap_problems.push_back(error.what());
    }
    input::controls player_input(keymap_settings);
    player_input.install(window.native());
    for (const auto& problem : keymap_problems)
        log_warn("keymap: {}", problem);
    for (const auto& issue : player_input.keymap().issues)
        if (issue.wz_error())
            log_warn("keymap: {}", issue.text);
    graphics::graphics_settings graphics_settings;
    const auto                  graphics_settings_file = paths.config.front() / "graphics_settings.json";
    try {
        graphics_settings = graphics::graphics_settings_load(graphics_settings_file);
    } catch (const std::exception& error) {
        log_warn("graphics settings: {}", error.what());
    }
    inspector_shared_state inspector_shared;
    const auto             inspector_settings_file = paths.config.front() / "inspector_settings.json";
    try {
        inspector_shared.settings = inspector_settings_load(inspector_settings_file);
    } catch (const std::exception& error) {
        log_warn("inspector settings: {}", error.what());
    }
    std::vector<input::scope_request> scope_requests;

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
    window.set_vertical_sync_mode(graphics_settings.vertical_sync);
    window.set_display_mode(graphics_settings.display);
    engine.initialize(window, shader_dir);

    graphics::render_scene scene;

    dom_render            ui_renderer;
    std::filesystem::path deposit_asset_directory;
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
        for (const auto& candidate : paths.assets)
            if (std::filesystem::is_directory(candidate / "deposits")) {
                deposit_asset_directory = candidate / "deposits";
                break;
            }
        if (deposit_asset_directory.empty())
            log_warn("assets/deposits not found; deposits are not drawn");

        ui_renderer.initialize(engine, unifont_path);
    }

    gameplay_asset_explorer                explorer;
    inventory_window                       inventory;
    factions_window                        factions;
    inspector_window                       inspector;
    chat_window                            chat;
    interaction_panel                      interactions;
    marker_overlay                         markers;
    // When G went down while carrying; the longer it is held, the faster the throw.
    std::optional<frame_clock::time_point> throw_started;
    constexpr double                       k_throw_tap_seconds = 0.2, k_throw_full_seconds = 1.2;
    const auto                             throw_speed = [&](frame_clock::time_point now) {
        const double held = std::chrono::duration<double>(now - *throw_started).count();
        return held < k_throw_tap_seconds ? 0.0f : static_cast<float>(std::min((held - k_throw_tap_seconds) / (k_throw_full_seconds - k_throw_tap_seconds), 1.0)) * k_throw_speed_limit;
    };
    quick_bar                           quick_slots;
    build_window                        build_options_window;
    std::vector<const floating_window*> v_game_windows_opened; // Least recently opened first.
    const auto                          opened = [&](const floating_window& window) {
        std::erase(v_game_windows_opened, &window);
        v_game_windows_opened.push_back(&window);
    };
    menu_screen menu;
    menu.settings.wz_vertical_sync_mode_supported = [&window](graphics::vertical_sync_mode mode) { return window.wz_vertical_sync_mode_supported(mode); };
    bool            wz_leave_requested{};
    dom_tree        ui_tree;
    // Screen pixel coordinates, origin top-left, +X right, +Y down, matching pipeline_simple's screen_to_clip.
    // General information sits top left, key bindings bottom left, window buttons top right, and
    // windows such as the asset explorer float above them.
    constexpr float k_hud_margin = 20;
    dom_root(ui_tree, static_cast<int>(input::scope_id::hud), {.height_mode = dom_size_mode::fixed});
    // The HUD and the game's windows, shrunk to nothing while the menu is open so that it shows the
    // world alone behind it. Nothing in it is drawn, pointed at or reached with Tab then.
    const auto       hud_layer   = ui_tree.create_box({.position = glm::vec2{}, .width_mode = dom_size_mode::fixed, .height_mode = dom_size_mode::fixed, .wz_clip = true}, ui_tree.root());
    const auto       hud_info    = ui_tree.create_box({.padding_left = k_hud_margin, .padding_top = k_hud_margin, .gap = ui_theme::k_gap}, hud_layer);
    // Toggled by clearing its text and background rather than removing it, so interaction handles stay valid.
    const auto       debug_panel = dom_panel(ui_tree, hud_info, dom_fit());
    const auto       debug_table = ui_tree.create_box({}, debug_panel);
    debug_table_view debug_table_cells;
    const auto       focus_help            = ui_tree.create_text(U"", {}, {}, hud_info);
    const auto       hud_keys              = ui_tree.create_box({.position = glm::vec2{}}, hud_layer);
    const auto       key_hints             = ui_tree.create_text(U"", {}, {}, hud_keys);
    constexpr float  k_window_button_width = 220;
    const auto       window_buttons        = ui_tree.create_box({.position = glm::vec2{}, .width_mode = dom_size_mode::fixed, .width = k_window_button_width, .gap = ui_theme::k_gap}, hud_layer);
    struct window_button {
        handle_dom_node button;
        std::string     title;
        act             action;
    };
    const std::array v_window_buttons{
        window_button{dom_button(ui_tree, window_buttons, {}), "Gameplay assets", act::game_explorer},
        window_button{dom_button(ui_tree, window_buttons, {}), "Factions",        act::game_factions},
        window_button{dom_button(ui_tree, window_buttons, {}), "Chat",            act::game_chat    },
        window_button{dom_button(ui_tree, window_buttons, {}), "Profiler",        act::perf_timeline},
        window_button{dom_button(ui_tree, window_buttons, {}), "Settings",        act::app_settings },
        window_button{dom_button(ui_tree, window_buttons, {}), "Menu",            act::app_menu     },
    };
    bool wz_debug_overlay_visible = false;

    // The main menu is the menu screen alone.
    dom_tree menu_tree;
    dom_root(menu_tree, static_cast<int>(input::scope_id::menu), {.height_mode = dom_size_mode::fixed});

    // Shared across both trees: its update() already detects the active dom_tree* changing and
    // clears hover/press/focus safely (see its own class comment), so no second instance is needed.
    dom_interaction_state ui_interaction;
    dom_tooltip_host      tooltips;
    perf_timeline         timeline;
    diagnostic_windows    diagnostics;

    app_mode                                  mode_state = app_mode::main_menu;
    std::unique_ptr<net::client_session>      session;
    std::unique_ptr<net::client_session>      joining; // From the Multiplayer page until ready.
    game_state*                               state{}; // presentation reads only the replica owned by this connection
    std::optional<client_state>               client;
    // A new session's world rendering, handed to the render thread with the next frame.
    std::unique_ptr<gameplay_world_rendering> p_opened_world;
    render_thread                             rendering(engine, scene, window, ui_renderer, background_thread_pool);
    const auto                                menu_context = [&] {
        menu_screen::context context{.p_atlas = &ui_renderer.atlas(), .p_keymap = &keymap_settings, .p_graphics_settings = &graphics_settings, .p_controls = &player_input, .saves = paths.saved_game.front(), .config = paths.config.front()};
        if (mode_state == app_mode::in_game)
            context.game = menu_screen::in_game{.wz_savable = slot && session->wz_local(), .wz_pausable = session->wz_local()};
        return context;
    };

    const auto close_session = [&] {
        p_opened_world.reset();
        rendering.release_world();
        if (client && state)
            release_client_terrain_interest(*client, *state);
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
        p_opened_world                          = std::make_unique<gameplay_world_rendering>();
        p_opened_world->deposit_asset_directory = deposit_asset_directory;
        state->attach_client_jobs(p_opened_world->terrain_renderer.background_work());
        mode_state = app_mode::in_game;
        log_info("connected as server player {}, {}-cell chunks", session->player(), terrain_system::k_chunk_size_in_cells);
    };
    if (loaded) {
        session = net::client_session::local(std::move(loaded));
        enter_session();
    } else if (const auto* join = std::get_if<launch_multiplayer_join>(&command)) {
        session = net::client_session::connect(join->endpoint, net::load_or_create_client_key(paths.config.front()), join->player_profile, paths.cache.front());
        enter_session();
    }

    log_info("profiling: {} records, {} stops and opens the native timeline, {} toggles the timeline", player_input.keys_text(act::perf_record), player_input.keys_text(act::perf_stop), player_input.keys_text(act::perf_timeline));

    auto  last_time   = frame_clock::now();
    auto  last_frame  = frame_clock::now();
    float accumulator = 0.0f;
    auto  last_save   = frame_clock::now();

    // Server ticks and network traffic run on every pass, also between frames.
    const auto advance_session = [&] {
        const float tick_seconds = state->engine.tick_seconds();
        if (menu.open && menu.wz_pause_while_open && session->wz_local())
            accumulator = 0;
        while (accumulator >= tick_seconds) {
            session->tick_local(background_thread_pool);
            accumulator -= tick_seconds;
        }
        session->pump(background_thread_pool);
        update_terrain_loading(*state, background_thread_pool);
    };

    while (!window.wz_should_close()) {
        rendering.rethrow_if_failed();
        // Sleeps until input, a frame request from the render thread or the next server tick. Shorter
        // timeouts round down to zero and would spin; frame passes run due ticks as well.
        if (rendering.wz_frame_requested())
            graphics::rendered_window::poll_events();
        else
            graphics::rendered_window::wait_events_timeout(mode_state == app_mode::in_game ? std::max(0.001f, state->engine.tick_seconds() - accumulator) : 0.1);
        window.refresh_framebuffer_size();
        const auto now  = frame_clock::now();
        accumulator    += std::min(std::chrono::duration<float>(now - last_time).count(), k_max_frame_time);
        last_time       = now;
        if (!rendering.wz_frame_requested()) {
            if (mode_state == app_mode::in_game)
                advance_session();
            continue;
        }

        // Input is read and the world is presented only when the render thread asks for a frame.
        perf_execution_scope frame_execution(perf_execution_kind::frame);
        perf_zone_cpu        frame_zone("frame");

        // Scopes come from last frame's layout: the hover chain first, then layers and the focus chain.
        {
            const auto mouse      = player_input.mouse_position();
            dom_tree&  shown_tree = mode_state == app_mode::main_menu ? menu_tree : ui_tree;
            const bool in_game    = mode_state == app_mode::in_game;
            const bool playing    = in_game && !menu.open;
            const auto shown_mode = in_game ? mode_scopes(*client) : std::vector{input::scope_id::menu};
            const auto shown_hit  = hit_test(shown_tree, shown_tree.root(), mouse);
            scope_requests.clear();
            // The menu takes the close action before anything hovered.
            if (!playing && menu.instance())
                scope_requests.push_back({static_cast<int>(input::scope_id::window), menu.instance(), false});
            if (timeline.wz_visible() && (diagnostics.wz_pointer_over(mouse) || diagnostics.wz_consumed_input())) {
                const auto& tree = diagnostics.tree();
                const auto  hit  = hit_test(tree, tree.root(), mouse);
                dom_scope_chain(tree, hit.wz_valid() ? hit : tree.root(), true, scope_requests);
            } else if (!playing || dom_wz_opaque(shown_tree, shown_hit))
                dom_scope_chain(shown_tree, shown_hit.wz_valid() ? shown_hit : shown_tree.root(), true, scope_requests);
            else
                for (const auto scope : shown_mode)
                    scope_requests.push_back({static_cast<int>(scope), 0, true});
            if (playing)
                for (const auto scope : shown_mode)
                    scope_requests.push_back({static_cast<int>(scope), 0, false});
            dom_scope_chain(shown_tree, shown_tree.root(), false, scope_requests);
            if (!playing && menu.shown() == menu_screen::page::settings)
                scope_requests.push_back({static_cast<int>(input::scope_id::settings), 0, false});
            dom_scope_chain(shown_tree, ui_interaction.focused(shown_tree), false, scope_requests);
            // Neither hovered nor focused, the close action goes to the window opened last.
            if (playing)
                for (const auto* p_window : v_game_windows_opened | std::views::reverse)
                    if (p_window->instance())
                        scope_requests.push_back({static_cast<int>(input::scope_id::window), p_window->instance(), false});
            player_input.update(scope_requests);
        }

        // Global controls work in both modes. The open frame is clipped to start/stop boundaries.
        const bool pointer_over_diagnostics = timeline.wz_visible() && diagnostics.wz_pointer_over(player_input.mouse_position());
        if (player_input.fired(act::perf_timeline))
            timeline.toggle();
        {
            const bool in_game      = mode_state == app_mode::in_game;
            const bool menu_visible = !in_game || menu.open;
            if (player_input.fired(act::app_settings)) {
                if (menu_visible && menu.shown() == menu_screen::page::settings)
                    menu.back(in_game);
                else {
                    menu.open = true;
                    menu.show(menu_screen::page::settings, menu_context());
                }
            } else if (in_game && player_input.fired(act::app_menu)) {
                menu.open = !menu.open;
                if (menu.open)
                    menu.show(menu_screen::page::none, menu_context());
            } else if (menu_visible && menu.wz_close_fired(player_input))
                menu.back(in_game);
        }
        if (player_input.fired(act::perf_record))
            begin_perf_capture(timeline, player_input);
        if (player_input.fired(act::perf_stop) && stop_and_log_perf_capture())
            timeline.show_latest();
        const auto [framebuffer_width, framebuffer_height] = window.framebuffer_size();
        const VkExtent2D window_extent{static_cast<uint32_t>(framebuffer_width), static_cast<uint32_t>(framebuffer_height)};
        diagnostics.update(timeline, player_input, {window_extent.width, window_extent.height}, ui_renderer.atlas());
        const bool  timeline_consumed_input = pointer_over_diagnostics || diagnostics.wz_consumed_input();
        const auto* p_timeline_canvas       = timeline.wz_visible() ? &diagnostics.canvas() : nullptr;
        const auto* p_diagnostics_tree      = timeline.wz_visible() ? &diagnostics.tree() : nullptr;

        const float frame_time = std::min(std::chrono::duration<float>(now - last_frame).count(), k_max_frame_time);
        last_frame             = now;

        if (mode_state == app_mode::in_game && std::exchange(wz_leave_requested, false)) {
            if (slot && session->ready())
                try {
                    session->save_local(*slot);
                } catch (const std::exception& error) {
                    log_error("save failed: {}", error.what());
                }
            explorer.open = inventory.open = factions.open = chat.open = menu.open = false;
            menu.hide(ui_interaction);
            explorer.hide(ui_tree, ui_interaction);
            inventory.hide(ui_tree, ui_interaction);
            factions.hide(ui_tree, ui_interaction);
            inspector.target.reset();
            inspector.hide(ui_tree, ui_interaction);
            chat.hide(ui_tree, ui_interaction);
            interactions.hide(ui_tree);
            markers.hide(ui_tree);
            quick_slots.hide(ui_tree);
            build_options_window.hide(ui_tree, ui_interaction);
            close_session();
            slot.reset();
            mode_state = app_mode::main_menu;
        }

        // UI reacts every render frame (not throttled to the fixed gameplay tick rate below) —
        // layout first (so hit-testing below sees this frame's computed_position/computed_size),
        // then interaction. Whichever tree is active for this mode is the only one touched.
        if (mode_state == app_mode::in_game) {
            session->pump(background_thread_pool);
            if (player_input.fired(act::game_explorer))
                explorer.open = !explorer.open;
            else if (explorer.window().wz_close_fired(player_input))
                explorer.open = false;
            if (explorer.open && !explorer.window().instance())
                opened(explorer.window());
            if (explorer.open)
                explorer.prepare(ui_tree, hud_layer, state->allowed_control_modes, state->engine, client->player, state->vessels(), client->focus, client->marked_assets, {window_extent.width, window_extent.height}, ui_interaction);
            if (player_input.fired(act::walker_inventory))
                inventory.open = !inventory.open;
            else if (inventory.window().wz_close_fired(player_input))
                inventory.open = false;
            {
                std::vector<interaction_option> options;
                if (client->focus.mode == player_game_control_mode::walker && !wz_camera_detached(*client) && !client->wz_building && !menu.open)
                    options = interaction_options(*client, *state);
                const auto selected = select_interaction(*client, options, player_input.axis(act::walker_interaction_pick).delta);
                if (selected && player_input.fired(act::walker_interaction_confirm)) {
                    const auto& chosen = options[*selected];
                    if (chosen.first)
                        session->submit(*chosen.first);
                    if (const auto* p_command = std::get_if<game_command>(&chosen.action))
                        session->submit(*p_command);
                    else if (const auto* p_storage = std::get_if<container_ref>(&chosen.action)) {
                        inventory.open   = true;
                        inventory.reveal = *p_storage;
                    } else
                        client->build_status = fmt::format("{}: {}", chosen.object, chosen.label);
                }
                interactions.prepare(ui_tree, hud_layer, options, selected, {window_extent.width, window_extent.height});
                const auto walker = std::ranges::find(client->displayed_character_walkers, client->focus.character, &character_walker_state::id);
                const bool wz_bar = client->focus.mode == player_game_control_mode::walker && !wz_camera_detached(*client) && !menu.open && walker != client->displayed_character_walkers.end();
                quick_slots.prepare(ui_tree, hud_layer, wz_bar ? &*walker : nullptr, {window_extent.width, window_extent.height});
                // G sets down what is carried in both hands; held longer, it throws it, faster the
                // longer it was held.
                const bool wz_carrying = walker != client->displayed_character_walkers.end() && client->focus.mode == player_game_control_mode::walker && drop_carried(*walker, 0);
                if (wz_carrying && player_input.active(act::walker_throw)) {
                    if (!throw_started)
                        throw_started = now;
                } else if (throw_started) {
                    if (wz_carrying)
                        session->submit(*drop_carried(*walker, throw_speed(now)));
                    throw_started.reset();
                }
            }
            for (int slot = 0; slot < 9; ++slot)
                for (const auto hand : {hand_side::main, hand_side::off})
                    if (player_input.fired(static_cast<act>(std::to_underlying(hand == hand_side::main ? act::walker_hold_1 : act::walker_hold_off_1) + slot))) {
                        const auto latest = state->vessels();
                        const auto me     = std::ranges::find(latest.character_walkers, client->focus.character, &character_walker_state::id);
                        if (me == latest.character_walkers.end() || !me->inventories)
                            continue;
                        const auto quick = quick_items(inventory_definitions_of(container_kind::character_walker), *me->inventories, {container_kind::character_walker, me->id});
                        if (static_cast<size_t>(slot) >= quick.size()) {
                            client->build_status = fmt::format("No quick item {}.", slot + 1);
                            continue;
                        }
                        const held_item chosen{quick[slot].inventory, quick[slot].p_stack->kind};
                        const auto&     current = hand == hand_side::main ? me->held_main_hand : me->held_off_hand;
                        session->submit(hold_item_command{.character = me->id, .hand = hand, .item = current == chosen ? std::nullopt : std::optional{chosen}});
                    }
            if (inventory.open && !inventory.window().instance())
                opened(inventory.window());
            if (inventory.open)
                inventory.prepare(ui_tree, hud_layer, state->vessels(), state->engine, client->player, client->build_status, player_input.active(act::inventory_split), inspector_shared, {window_extent.width, window_extent.height}, player_input.mouse_position(), ui_interaction);
            if (player_input.fired(act::ui_inspect))
                for (auto node = ui_interaction.hovered(ui_tree); const dom_node* p_node = ui_tree.get(node); node = p_node->parent)
                    if (p_node->on_inspect) {
                        p_node->on_inspect();
                        break;
                    }
            if (auto requested = std::exchange(inspector_shared.requested, std::nullopt))
                inspector.target = std::move(*requested);
            // While looking, the pointer is hidden and the crosshair marks the view's centre.
            if (player_input.fired(act::game_inspect)) {
                const glm::vec2 viewport{window_extent.width, window_extent.height};
                if (const auto object = hovered_world_object_at(*client, viewport, player_input.active(act::view_look) ? viewport * 0.5f : player_input.mouse_position()))
                    inspector.target = std::visit([](const auto& value) -> inspected_object { return value; }, *object);
            } else if (inspector.window().wz_close_fired(player_input))
                inspector.target.reset();
            if (inspector.target && !inspector.window().instance())
                opened(inspector.window());
            inspector_shared.inspect_keys = player_input.keys_text(act::general_inspect);
            inspector.prepare(ui_tree, hud_layer, *client, state->terrain_world().seed(), inspector_shared, {window_extent.width, window_extent.height}, ui_interaction);
            if (std::exchange(inspector_shared.wz_settings_changed, false))
                try {
                    inspector_settings_save(inspector_settings_file, inspector_shared.settings);
                } catch (const std::exception& error) {
                    log_warn("inspector settings: {}", error.what());
                }
            if (player_input.fired(act::game_factions))
                factions.open = !factions.open;
            else if (factions.window().wz_close_fired(player_input))
                factions.open = false;
            if (factions.open && !factions.window().instance())
                opened(factions.window());
            if (factions.open)
                factions.prepare(ui_tree, hud_layer, client->factions, client->player, state->rules, {window_extent.width, window_extent.height}, ui_interaction);
            for (const auto& line : session->take_chat_lines())
                chat.add(line, now);
            if (player_input.fired(act::game_chat))
                chat.focus_line();
            else if (chat.window().wz_close_fired(player_input))
                chat.open = false;
            if (chat.open && !chat.window().instance())
                opened(chat.window());
            if (chat.open)
                chat.prepare(ui_tree, hud_layer, ui_renderer.atlas(), {window_extent.width, window_extent.height}, ui_interaction);
            if (auto said = std::exchange(chat.said, std::nullopt))
                session->say(std::move(*said));
        }
        if (!explorer.open)
            explorer.hide(ui_tree, ui_interaction);
        if (!inventory.open)
            inventory.hide(ui_tree, ui_interaction);
        if (!factions.open)
            factions.hide(ui_tree, ui_interaction);
        if (mode_state != app_mode::in_game)
            inspector.hide(ui_tree, ui_interaction);
        if (!chat.open)
            chat.hide(ui_tree, ui_interaction);
        dom_tree& active_tree = mode_state == app_mode::main_menu ? menu_tree : ui_tree;
        if (mode_state == app_mode::main_menu || menu.open)
            menu.prepare(active_tree, active_tree.root(), {window_extent.width, window_extent.height}, menu_context(), ui_interaction);
        else
            menu.hide(ui_interaction);
        if (mode_state != app_mode::main_menu || menu.shown() != menu_screen::page::multiplayer) {
            joining.reset();
            menu.multiplayer.set_joining({});
        }
        if (mode_state == app_mode::main_menu)
            menu_tree.get(menu_tree.root())->style.height = static_cast<float>(window_extent.height);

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
            std::string                              status;
            bool                                     roll_hidden = false;
            std::vector<act>                         hidden;
            std::vector<std::pair<act, std::string>> labels;
            if (client->focus.mode == player_game_control_mode::walker) {
                const auto shown = std::ranges::find(client->displayed_character_walkers, client->focus.character, &character_walker_state::id);
                if (shown != client->displayed_character_walkers.end()) {
                    const auto motion = unit_motion(*client, *state, shown->position, shown->linear_velocity, shown->carrier, shown->carrier_body, shown->reference * shown->gravity);
                    status            = fmt::format("{} | {}\n{}", shown->carrier ? fmt::format("Carried by vessel {}", shown->carrier) : "Free", shown->grounded ? "Grounded" : "EVA", unit_readout(motion));
                    if (shown->inventories) {
                        const auto name_of = [&](const std::optional<held_item>& held) -> std::string_view {
                            const auto* p_stack = held_stack(*shown->inventories, shown->id, held);
                            return p_stack ? std::string_view{item_definition_of(p_stack->kind).name} : std::string_view{"nothing"};
                        };
                        if (wz_hands_busy(*shown->inventories))
                            status += " | Hands busy carrying";
                        else if (shown->held_main_hand || shown->held_off_hand)
                            status += fmt::format(" | Main hand {}, off hand {}", name_of(shown->held_main_hand), name_of(shown->held_off_hand));
                    }
                    if (gravity_alignment(motion.gravity) >= 1)
                        roll_hidden = true;
                    if (const auto seat = displayed_seat(*client, *shown)) {
                        const auto* p_kind  = seat_kind_of(*seat->second, shown->seat_index);
                        status             += fmt::format(" | On the {} of the {}", p_kind ? p_kind->name : "seat", part_definition(seat->second->kind).name);
                        hidden.insert(hidden.end(), {act::walker_move_x, act::walker_move_y, act::walker_move_z});
                        const auto slots = [&](act first, size_t count, const std::vector<std::string>* p_names) {
                            for (size_t i = 0; i < count; ++i) {
                                const auto action = static_cast<act>(std::to_underlying(first) + i);
                                if (p_names && i < p_names->size())
                                    labels.emplace_back(action, (*p_names)[i]);
                                else
                                    hidden.push_back(action);
                            }
                        };
                        slots(act::seat_axis_1, k_seat_axes, p_kind ? &p_kind->axes : nullptr);
                        slots(act::seat_button_1, k_seat_buttons, p_kind ? &p_kind->buttons : nullptr);
                        if (p_kind && std::ranges::any_of(p_kind->behaviours, [](const seat_behaviour& behaviour) { return std::holds_alternative<seat_behaviour_command_vessel>(behaviour); })) {
                            const auto& vessel  = *seat->first;
                            const auto  ship    = unit_motion(*client, *state, vessel.position, vessel.linear_velocity, vessel.carrier, 0, std::nullopt);
                            status             += fmt::format("\nVessel {}: throttle {:.0f}%, buoyancy {:.0f}%{} | {} | {:.1f} deg/s spin", vessel.id, vessel.commands.throttle * 100, vessel.commands.buoyancy * 100, vessel.gas_temperature != 0 ? fmt::format(", gas {:.0f} K", vessel.gas_temperature) : std::string{}, unit_readout(ship), glm::degrees(glm::length(vessel.angular_velocity)));
                        }
                    }
                    if (shown->extract)
                        status += " | Gathering";
                }
            }
            if (client->focus.mode == player_game_control_mode::fixed)
                status = fmt::format("{} opens Gameplay assets, where you create a character or choose one to walk.", player_input.keys_text(act::game_explorer));
            if (client->wz_building)
                status = fmt::format("Building, {} selected{}{}", build_palette_entry_name(client->build_choice), status.empty() ? "" : " | ", status);
            // Hide what the view ignores: zoom only orbits, only a character's camera detaches, and
            // full gravity keeps a view level.
            const bool follows = client->focus.mode == player_game_control_mode::walker;
            if (roll_hidden || gravity_alignment(glm::vec3{terrain_system::environment_at(state->terrain_world().seed(), client->camera.position).gravity}) >= 1)
                hidden.push_back(act::camera_roll);
            if (roll_hidden)
                hidden.push_back(act::walker_roll);
            if (!follows)
                hidden.push_back(act::camera_detach);
            if (!interactions.wz_shown())
                hidden.insert(hidden.end(), {act::walker_interaction_pick, act::walker_interaction_confirm});
            const auto focused = std::ranges::find(client->displayed_character_walkers, client->focus.character, &character_walker_state::id);
            if (client->focus.mode != player_game_control_mode::walker || focused == client->displayed_character_walkers.end() || !drop_carried(*focused, 0))
                hidden.push_back(act::walker_throw);
            else if (throw_started && throw_speed(frame_clock::now()) > 0)
                labels.emplace_back(act::walker_throw, fmt::format("Throw, {:.0f}%", throw_speed(frame_clock::now()) / k_throw_speed_limit * 100));
            if (!client->camera_orbit_vessel)
                hidden.push_back(act::camera_zoom);
            if (!wz_can_build(*client))
                hidden.push_back(act::game_build);
            if (client->camera_orbit_vessel)
                status = fmt::format("Orbiting vessel {}, {} looks through the eyes again{}{}", client->camera_orbit_vessel, player_input.keys_text(act::camera_detach), status.empty() ? "" : " | ", status);
            else if (wz_camera_detached(*client))
                status = fmt::format("Free camera, {} follows again{}{}", player_input.keys_text(act::camera_detach), status.empty() ? "" : " | ", status);
            const auto hints              = player_input.hints(hidden, labels);
            ui_tree.get(focus_help)->text = to_u32string(fmt::format("{}{}{}{}{}{}{}", focus_label(client->focus), status.empty() ? "" : "\n", status, client->build_hint.empty() ? "" : "\n", client->build_hint, client->build_status.empty() ? "" : "\n", client->build_status));
            ui_tree.get(key_hints)->text  = to_u32string(hints);
            const glm::vec2 extent{window_extent.width, window_extent.height};
            ui_tree.get(ui_tree.root())->style.height   = extent.y;
            auto& hud_layer_style                       = ui_tree.get(hud_layer)->style;
            hud_layer_style.width                       = menu.open ? 0 : extent.x;
            hud_layer_style.height                      = menu.open ? 0 : extent.y;
            hud_layer_style.wz_pointer_transparent      = menu.open;
            ui_tree.get(window_buttons)->style.position = glm::vec2{extent.x - k_hud_margin - k_window_button_width, k_hud_margin};
            if (player_input.scope_active(input::scope_id::mode_build)) {
                if (player_input.fired(act::build_window))
                    build_options_window.open = !build_options_window.open;
                else if (build_options_window.window().wz_close_fired(player_input))
                    build_options_window.open = false;
            }
            if (player_input.scope_active(input::scope_id::mode_build) && build_options_window.open) {
                build_window_keys keys{
                    .slots  = std::vector<std::string>(build_palette_entries().size()),
                    .pitch  = player_input.keys_text(act::build_spin_x),
                    .yaw    = player_input.keys_text(act::build_spin_y),
                    .roll   = player_input.keys_text(act::build_spin_z),
                    .reset  = player_input.keys_text(act::build_reset),
                    .center = player_input.keys_text(act::build_center),
                    .fit    = player_input.keys_text(act::build_fit),
                    .remove = player_input.keys_text(act::build_remove),
                    .attach = player_input.keys_text(act::build_attach)};
                for (size_t slot = 0; slot < k_build_slot_keys && slot < keys.slots.size(); ++slot)
                    keys.slots[slot] = player_input.keys_text(static_cast<act>(std::to_underlying(act::build_slot_1) + slot));
                const auto*         p_part = std::get_if<part_kind>(&client->build_choice);
                const build_options options{
                    .choice      = client->build_choice,
                    .parameters  = p_part ? chosen_part_parameters(*client, *p_part) : std::vector<float>{},
                    .rotation    = client->build_rotation,
                    .wz_rigid    = p_part && client->build_rigid.contains(*p_part),
                    .wz_centered = client->wz_build_centered,
                    .wz_fit      = client->wz_build_fit};
                if (!build_options_window.window().instance())
                    opened(build_options_window.window());
                build_options_window.prepare(ui_tree, hud_layer, ui_renderer.atlas(), options, keys, extent, ui_interaction);
                if (const auto changed = std::exchange(build_options_window.changed, std::nullopt)) {
                    if (const auto* p_kind = std::get_if<part_kind>(&changed->choice); p_kind && changed->choice == options.choice) {
                        client->build_parameters[*p_kind] = changed->parameters;
                        if (changed->wz_rigid)
                            client->build_rigid.insert(*p_kind);
                        else
                            client->build_rigid.erase(*p_kind);
                    }
                    client->build_choice      = changed->choice;
                    client->build_rotation    = changed->rotation;
                    client->wz_build_centered = changed->wz_centered;
                    client->wz_build_fit      = changed->wz_fit;
                    if (!changed->wz_fit && options.wz_fit)
                        client->fit_start.reset();
                }
            } else
                build_options_window.hide(ui_tree, ui_interaction);
            auto& keys_box          = *ui_tree.get(hud_keys);
            keys_box.style.position = glm::vec2{k_hud_margin, extent.y - k_hud_margin - keys_box.computed_size.y};
            if (const auto bar = quick_slots.top_left(ui_tree); bar && k_hud_margin + keys_box.computed_size.x > bar->x)
                keys_box.style.position->y = std::min(keys_box.style.position->y, bar->y - ui_theme::k_gap - keys_box.computed_size.y);
            chat.prepare_recent(ui_tree, hud_layer, {k_hud_margin, keys_box.style.position->y - ui_theme::k_gap}, now);
            for (const auto& item : v_window_buttons) {
                const bool wz_open = item.action == act::game_explorer ? explorer.open : item.action == act::game_factions ? factions.open
                                                                                     : item.action == act::game_chat       ? chat.open
                                                                                     : item.action == act::app_settings    ? menu.open && menu.shown() == menu_screen::page::settings
                                                                                     : item.action == act::app_menu        ? menu.open
                                                                                                                           : timeline.wz_visible();
                dom_button_set(ui_tree, item.button, {.label = to_u32string(fmt::format("{} ({})", item.title, player_input.keys_text(item.action))), .action = static_cast<int>(item.action), .wz_selected = wz_open});
            }
            if (player_input.fired(act::game_debug))
                wz_debug_overlay_visible = !wz_debug_overlay_visible;
            if (player_input.fired(act::game_lod)) {
                client->wz_terrain_lod_coloring = !client->wz_terrain_lod_coloring;
                log_info("terrain LOD coloring {} ({})", client->wz_terrain_lod_coloring ? "enabled" : "disabled", player_input.keys_text(act::game_lod));
            }
            if (player_input.fired(act::game_mesh)) {
                using enum graphics::terrain_render::terrain_mesh_algorithm;
                client->terrain_mesh_algorithm = client->terrain_mesh_algorithm == smooth ? cubic : smooth;
                log_info("terrain mesh algorithm switched to {} ({})", client->terrain_mesh_algorithm == smooth ? "smooth" : "cubic", player_input.keys_text(act::game_mesh));
            }
            if (dom_node* p_debug_panel = ui_tree.get(debug_panel))
                p_debug_panel->style.background_color = wz_debug_overlay_visible ? ui_theme::k_overlay : glm::vec4{0.0f};
            debug_table_cells.show(ui_tree, debug_table, wz_debug_overlay_visible ? build_debug_rows(*client, *state, frame_time, player_input) : std::vector<debug_table_row>{});
        }

        layout_tree(active_tree, active_tree.root(), {window_extent.width, window_extent.height}, ui_renderer.atlas());
        // The diagnostics windows lie over the active tree and take the pointer first.
        if (!timeline_consumed_input)
            ui_interaction.update(active_tree, active_tree.root(), player_input);
        else {
            ui_interaction.reset(active_tree);
            player_input.set_text_input(std::nullopt);
        }
        {
            const glm::vec2                   viewport{window_extent.width, window_extent.height};
            std::optional<dom_tooltip_source> offered;
            if (mode_state == app_mode::in_game && !timeline_consumed_input && !player_input.active(act::view_look) && !dom_wz_opaque(active_tree, ui_interaction.hovered(active_tree)))
                if (const auto object = hovered_world_object_at(*client, viewport, player_input.mouse_position()))
                    if (auto source = world_object_tooltip(*client, state->terrain_world().seed(), *object, inspector_shared); source.build)
                        offered = std::move(source);
            if (tooltips.update(active_tree, viewport, frame_time, player_input, ui_interaction, offered ? &*offered : nullptr))
                layout_tree(active_tree, active_tree.root(), viewport, ui_renderer.atlas());
        }
        if (const auto applied = menu.settings.take_applied_keymap()) {
            keymap_settings = *applied;
            try {
                input::keymap_save(keymap_file, keymap_settings);
            } catch (const std::exception& error) {
                log_warn("keymap: {}", error.what());
            }
            player_input.set_keymap(keymap_settings);
            log_info("keymap applied and saved to {}", keymap_file.string());
        }
        if (const auto applied = menu.settings.take_applied_graphics_settings()) {
            graphics_settings = *applied;
            window.set_display_mode(graphics_settings.display);
            try {
                graphics::graphics_settings_save(graphics_settings_file, graphics_settings);
            } catch (const std::exception& error) {
                log_warn("graphics settings: {}", error.what());
            }
            log_info("graphics settings saved to {}", graphics_settings_file.string());
        }
        if (mode_state == app_mode::in_game) {
            for (auto& request : std::exchange(inventory.requests, {}))
                session->submit(std::move(request));
            if (auto command = std::exchange(factions.command, std::nullopt))
                session->submit(std::move(*command));
            if (std::exchange(explorer.create_character_requested, false)) {
                request_character_walker_creation(*client, *session, state->vessels());
                explorer.open = false;
            }
            if (const auto choice = std::exchange(explorer.selection, std::nullopt))
                if (select_gameplay_focus(*client, *state, *choice))
                    explorer.open = false;
            if (const auto toggled = std::exchange(explorer.mark_toggled, std::nullopt))
                if (!client->marked_assets.erase(*toggled))
                    client->marked_assets.insert(*toggled);
        }
        bool wz_save_requested{};
        if (const auto request = menu.take_request())
            switch (*request) {
            case menu_screen::request::save:
                wz_save_requested = true;
                break;
            case menu_screen::request::leave:
                wz_leave_requested = true;
                break;
            case menu_screen::request::quit:
                // The same as the operating system asking the window to close.
                window.request_close();
                break;
            }

        if (mode_state == app_mode::main_menu) {
            auto& worlds      = menu.worlds;
            auto& multiplayer = menu.multiplayer;
            auto& data_editor = menu.data_editor;
            if (auto request = worlds.take_request()) {
                try {
                    std::unique_ptr<net::server_session> authority;
                    if (request->directory.empty()) {
                        const auto stamp   = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
                        request->directory = paths.saved_game.front() / fmt::format("world-{:020}", stamp);
                        authority          = net::server_session::create_world(request->directory, request->options, request->content);
                    } else
                        authority = net::server_session::load_world(request->directory, {}, false, request->options);
                    session = net::client_session::local(std::move(authority));
                    enter_session();
                    menu.show(menu_screen::page::none, menu_context());
                    slot        = request->directory;
                    last_time   = frame_clock::now();
                    last_frame  = last_time;
                    accumulator = 0.0f;
                } catch (const std::exception& error) {
                    worlds.set_problem(error.what());
                }
            }
            if (auto content = data_editor.take_test()) {
                try {
                    const world_options defaults;
                    session = net::client_session::local(std::make_unique<net::server_session>(defaults.seed, defaults.allowed_control_modes, defaults.carry, std::move(content), defaults.engine));
                    enter_session();
                    slot.reset();
                    last_time   = frame_clock::now();
                    last_frame  = last_time;
                    accumulator = 0.0f;
                } catch (const std::exception& error) {
                    session.reset();
                    data_editor.set_problem(error.what());
                }
            }
            if (auto request = multiplayer.take_request())
                try {
                    joining = net::client_session::connect(request->address, net::load_or_create_client_key(paths.config.front()), request->player_profile, paths.cache.front());
                    multiplayer.set_joining(request->address);
                } catch (const std::exception& error) {
                    multiplayer.set_problem(error.what());
                }
            if (multiplayer.take_cancel()) {
                joining.reset();
                multiplayer.set_joining({});
            }
            if (joining)
                try {
                    joining->pump(background_thread_pool);
                    if (joining->ready()) {
                        session = std::move(joining);
                        multiplayer.set_joining({});
                        enter_session();
                        menu.show(menu_screen::page::none, menu_context());
                        slot.reset();
                        last_time   = frame_clock::now();
                        last_frame  = last_time;
                        accumulator = 0.0f;
                    }
                } catch (const std::exception& error) {
                    joining.reset();
                    multiplayer.set_joining({});
                    multiplayer.set_problem(error.what());
                }
        } else {
            // Camera navigation is presentation-local (client_state), updated once per rendered
            // frame with real frame time. Updating it before terrain attention keeps streaming on
            // this frame's viewpoint instead of trailing fast movement by one rendered frame.
            update_client_gameplay(*client, *state, *session, player_input, frame_time);
            update_vessel_builder(*client, *session, player_input, {window_extent.width, window_extent.height}, frame_time);
            update_client_terrain_interest(*client, *state);
            if (menu.open)
                markers.hide(ui_tree);
            else
                markers.prepare(ui_tree, hud_layer, *client, {window_extent.width, window_extent.height}, ui_renderer.atlas());

            constexpr double terraform_radius = 3.0;
            constexpr double terraform_reach  = 8.0;
            const glm::dvec3 view_direction   = glm::normalize(client->camera.target - client->camera.position);
            const glm::dvec3 terraform_center = client->camera.position + view_direction * terraform_reach;
            if (player_input.fired(act::terrain_extract))
                session->submit(extract_terrain_command{.center = terraform_center, .radius = terraform_radius});
            if (player_input.fired(act::terrain_add))
                session->submit(terraform_command{.center = terraform_center, .radius = terraform_radius, .operation = terrain_system::terraform_operation::add_solid});

            advance_session();
            for (const auto& receipt : session->take_receipts())
                if (receipt.value.status != command_status::queued) {
                    if (std::holds_alternative<spawn_vessel_command>(receipt.submitted))
                        client->build_on_spawn.reset();
                    if (std::holds_alternative<spawn_character_walker_command>(receipt.submitted))
                        client->walk_on_spawn.reset();
                    if (!is_terrain_command(receipt.submitted))
                        client->build_status = vessel_status_text(receipt.value.status);
                    log_gameplay(log_level::error, "Command {} rejected (status {})", receipt.sequence, static_cast<int>(receipt.value.status));
                }
            for (const auto& result : session->take_results()) {
                if (result.status != command_status::applied) {
                    client->build_status = vessel_status_text(result.status);
                    if (!result.vessel && !result.character) {
                        client->build_on_spawn.reset();
                        client->walk_on_spawn.reset();
                    }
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

            if (slot && (now - last_save >= std::chrono::seconds{15} || wz_save_requested)) {
                try {
                    session->save_local(*slot);
                    if (wz_save_requested)
                        menu.notice = "Game saved.";
                } catch (const std::exception& error) {
                    menu.notice = client->build_status = error.what();
                    log_error("save failed: {}", error.what());
                }
                last_save = now;
            }
        }

        render_frame_packet packet{.perf_frame_id = t_perf_context.frame_id, .p_opened_world = std::move(p_opened_world), .ui = rendering.take_spare_ui_batches(), .graphics_settings = graphics_settings};
        ui_renderer.collect_frame(active_tree, active_tree.root(), packet.ui, p_timeline_canvas, p_diagnostics_tree);
        if (mode_state == app_mode::in_game)
            packet.world = extract_gameplay_world_frame(*client, *state, {window_extent.width, window_extent.height});
        rendering.submit(std::move(packet));
    }

    if (slot && session && session->ready())
        session->save_local(*slot);
    close_session();
    rendering.stop();

    engine.wait_idle();

    log_info("RetroDrive shutting down");
}
