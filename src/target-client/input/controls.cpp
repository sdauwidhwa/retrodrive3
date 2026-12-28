#include "input/controls.hpp"
#include "utils/utf8.hpp"
#include <GLFW/glfw3.h>
#include <algorithm>
#include <cmath>
#include <fmt/format.h>
#include <utility>
#ifdef _WIN32
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>
#include <imm.h>
#endif

namespace input {
namespace {
// GLFW takes one callback per slot and the window user pointer belongs to rendered_window.
controls* g_p_controls{nullptr};

auto on_key(GLFWwindow*, int key, int, int action, int) -> void {
    if (g_p_controls && key >= 0 && action != GLFW_REPEAT)
        g_p_controls->push({
            glfwGetTime(),
            event::button{{source_kind::key, static_cast<int16_t>(key)}, action == GLFW_PRESS}
        });
}

auto on_char(GLFWwindow*, unsigned int codepoint) -> void {
    if (g_p_controls)
        g_p_controls->type(codepoint);
}

auto on_mouse_button(GLFWwindow*, int button, int action, int) -> void {
    if (g_p_controls && button >= 0)
        g_p_controls->push({
            glfwGetTime(),
            event::button{{source_kind::mouse_button, static_cast<int16_t>(button)}, action == GLFW_PRESS}
        });
}

auto on_cursor_position(GLFWwindow* window, double x, double y) -> void {
    if (!g_p_controls)
        return;
    // Cursor positions arrive in screen coordinates; the UI and renderer work in framebuffer pixels.
    int window_width{1}, window_height{1}, framebuffer_width{1}, framebuffer_height{1};
    glfwGetWindowSize(window, &window_width, &window_height);
    glfwGetFramebufferSize(window, &framebuffer_width, &framebuffer_height);
    const float scale_x = window_width > 0 ? static_cast<float>(framebuffer_width) / static_cast<float>(window_width) : 1.0f;
    const float scale_y = window_height > 0 ? static_cast<float>(framebuffer_height) / static_cast<float>(window_height) : 1.0f;
    g_p_controls->move_cursor({static_cast<float>(x) * scale_x, static_cast<float>(y) * scale_y}, glfwGetTime());
}

auto on_scroll(GLFWwindow*, double x, double y) -> void {
    if (g_p_controls)
        g_p_controls->scroll({static_cast<float>(x), static_cast<float>(y)}, glfwGetTime());
}

auto on_window_focus(GLFWwindow*, int focused) -> void {
    // GLFW sends no releases for keys held while focus is away.
    if (g_p_controls && !focused)
        g_p_controls->push({glfwGetTime(), event::focus_lost{}});
}
}

controls::controls(const input::keymap& settings)
    : m_resolver(compile(game_schema(), settings)) {}

auto controls::set_keymap(const input::keymap& settings) -> void {
    m_resolver = resolver(compile(game_schema(), settings));
}

auto controls::set_preview(const keymap_compiled* p_keymap) -> void {
    if (p_keymap)
        m_preview.emplace(*p_keymap);
    else
        m_preview.reset();
}

auto controls::begin_capture() -> void {
    // The bindings let go of everything first, so no state stays on while the keys are away.
    push({glfwGetTime(), event::focus_lost{}});
    m_capture_from = m_v_events.size();
    m_capture      = capture_state{};
}

auto controls::take_capture() -> std::optional<chord> {
    if (!m_capture || !m_capture->wz_done)
        return std::nullopt;
    const auto out = m_capture->result;
    m_capture.reset();
    return out;
}

auto controls::capture(const event& item) -> bool {
    auto& state = *m_capture;
    if (std::holds_alternative<event::focus_lost>(item.what)) {
        state = {.wz_done = true};
        return false;
    }
    const auto* button = std::get_if<event::button>(&item.what);
    if (!button)
        return false;
    const auto finish = [&](source terminal) {
        chord keys{.terminal = terminal};
        for (const auto key : state.v_down)
            if (key != terminal)
                keys.modifiers.push_back(either_of(key).value_or(key));
        std::ranges::sort(keys.modifiers);
        keys.modifiers.erase(std::ranges::unique(keys.modifiers).begin(), keys.modifiers.end());
        state = {.result = keys, .wz_done = true};
    };
    if (button->wz_down) {
        if (button->value.kind == source_kind::wheel)
            finish(button->value);
        else if (button->value == source{source_kind::key, GLFW_KEY_ESCAPE} && state.v_down.empty())
            state = {.wz_done = true};
        else if (!std::ranges::contains(state.v_down, button->value)) {
            state.v_down.push_back(button->value);
            state.terminal = button->value;
        }
        return true;
    }
    // Releases of keys pressed before the capture still reach the bindings.
    if (!std::ranges::contains(state.v_down, button->value))
        return false;
    finish(state.terminal);
    return true;
}

auto controls::type(char32_t codepoint) -> void {
    const bool wz_control     = codepoint < 0x20 || (codepoint >= 0x7f && codepoint < 0xa0);
    const bool wz_not_a_value = (codepoint >= 0xd800 && codepoint < 0xe000) || codepoint > 0x10ffff || (codepoint & 0xfffe) == 0xfffe || (codepoint >= 0xfdd0 && codepoint < 0xfdf0);
    if (!wz_control && !wz_not_a_value && m_typing.size() < 1024)
        m_typing.push_back(codepoint);
}

auto controls::clipboard() const -> std::u32string {
    const char* p_text = m_p_window ? glfwGetClipboardString(m_p_window) : nullptr;
    return p_text ? to_u32string(p_text) : std::u32string{};
}

auto controls::set_clipboard(std::u32string_view text) const -> void {
    if (m_p_window)
        glfwSetClipboardString(m_p_window, to_utf8(text).c_str());
}

auto controls::apply_text_input() -> void {
    m_resolver.set_text_capture(m_text_request.has_value());
    if (m_wz_text_known && m_text_request == m_text_applied)
        return;
    const bool wz_switched = !m_wz_text_known || m_text_request.has_value() != m_text_applied.has_value();
    m_text_applied         = m_text_request;
    m_wz_text_known        = true;
#ifdef _WIN32
    if (!m_p_window)
        return;
    HWND window = glfwGetWin32Window(m_p_window);
    if (wz_switched && !m_text_request)
        if (HIMC context = ImmGetContext(window)) {
            ImmNotifyIME(context, NI_COMPOSITIONSTR, CPS_CANCEL, 0);
            ImmReleaseContext(window, context);
        }
    if (wz_switched)
        ImmAssociateContextEx(window, nullptr, m_text_request ? IACE_DEFAULT : 0);
    if (!m_text_request)
        return;
    // The input method draws its own composition and candidate windows; both go to the caret.
    int window_width{1}, window_height{1}, framebuffer_width{1}, framebuffer_height{1};
    glfwGetWindowSize(m_p_window, &window_width, &window_height);
    glfwGetFramebufferSize(m_p_window, &framebuffer_width, &framebuffer_height);
    const float scale_x = framebuffer_width > 0 ? static_cast<float>(window_width) / static_cast<float>(framebuffer_width) : 1.0f;
    const float scale_y = framebuffer_height > 0 ? static_cast<float>(window_height) / static_cast<float>(framebuffer_height) : 1.0f;
    const auto& caret   = *m_text_request;
    const RECT  area{static_cast<LONG>(caret.position.x * scale_x), static_cast<LONG>(caret.position.y * scale_y), static_cast<LONG>(caret.position.x * scale_x) + 1, static_cast<LONG>((caret.position.y + caret.height) * scale_y)};
    if (HIMC context = ImmGetContext(window)) {
        COMPOSITIONFORM composition{
            .dwStyle      = CFS_FORCE_POSITION,
            .ptCurrentPos = {area.left, area.top}
        };
        ImmSetCompositionWindow(context, &composition);
        CANDIDATEFORM candidate{
            .dwIndex      = 0,
            .dwStyle      = CFS_EXCLUDE,
            .ptCurrentPos = {area.left, area.bottom},
            .rcArea       = area
        };
        ImmSetCandidateWindow(context, &candidate);
        ImmReleaseContext(window, context);
    }
#endif
}

auto controls::install(GLFWwindow* window) -> void {
    g_p_controls = this;
    m_p_window   = window;
    glfwSetKeyCallback(window, on_key);
    glfwSetCharCallback(window, on_char);
    glfwSetMouseButtonCallback(window, on_mouse_button);
    glfwSetCursorPosCallback(window, on_cursor_position);
    glfwSetScrollCallback(window, on_scroll);
    glfwSetWindowFocusCallback(window, on_window_focus);
    m_wz_text_known = false;
    apply_text_input();
}

auto controls::move_cursor(glm::vec2 position, double time) -> void {
    if (m_wz_cursor_known) {
        const auto delta = position - m_mouse_position;
        if (delta.x != 0)
            push({
                time,
                event::movement{motion::mouse_x, delta.x}
            });
        if (delta.y != 0)
            push({
                time,
                event::movement{motion::mouse_y, delta.y}
            });
    }
    m_mouse_position  = position;
    m_wz_cursor_known = true;
}

auto controls::scroll(glm::vec2 offset, double time) -> void {
    if (offset.x != 0)
        push({
            time,
            event::movement{motion::wheel_x, offset.x}
        });
    if (offset.y != 0)
        push({
            time,
            event::movement{motion::wheel_y, offset.y}
        });
    // Smooth wheels and touchpads report fractions; a step fires per whole notch.
    m_wheel_steps    += offset;
    const auto steps  = [&](float& total, source::wheel_code positive, source::wheel_code negative) {
        for (; std::abs(total) >= 1; total -= std::copysign(1.0f, total))
            push({
                time,
                event::button{{source_kind::wheel, total > 0 ? positive : negative}, true}
            });
    };
    steps(m_wheel_steps.y, source::wheel_up, source::wheel_down);
    steps(m_wheel_steps.x, source::wheel_right, source::wheel_left);
}

auto controls::update(std::span<const scope_request> scopes) -> void {
    m_v_triggered = std::exchange(m_v_clicked, {});
    if (m_capture) {
        std::vector<event> kept;
        for (size_t i = 0; i < m_v_events.size(); ++i)
            if (i < m_capture_from || !m_capture || m_capture->wz_done || !capture(m_v_events[i]))
                kept.push_back(std::move(m_v_events[i]));
        m_v_events = std::move(kept);
    }
    m_capture_from = 0;
    m_typed        = std::exchange(m_typing, {});
    apply_text_input();
    const auto time = glfwGetTime();
    m_resolver.update(m_v_events, scopes, time);
    if (m_preview)
        m_preview->update(m_v_events, m_v_preview_scopes, time);
    m_v_events.clear();
}

auto controls::count(act action) const -> int {
    return m_resolver.count(index(action), resolver::change_kind::fired) + static_cast<int>(std::ranges::count(m_v_triggered, index(action)));
}

auto controls::keys_text(int action) const -> std::string {
    return input::keys_text(keymap(), action);
}

auto controls::hints(std::span<const act> hidden, std::span<const std::pair<act, std::string>> labels) const -> std::string {
    std::vector<int> shown;
    for (int action = 0; action < static_cast<int>(keymap().actions.size()); ++action) {
        const auto& declared = keymap().actions[action];
        if (declared.hint > 0 && declared.scope >= 0 && m_resolver.wz_scope_active(declared.scope) && !std::ranges::contains(hidden, static_cast<act>(action)) && !keys_text(action).empty())
            shown.push_back(action);
    }
    std::ranges::stable_sort(shown, std::greater{}, [&](int action) { return keymap().actions[action].hint; });
    // One binding per line, labels aligned after the widest key text.
    size_t width{};
    for (const auto action : shown)
        width = std::max(width, keys_text(action).size());
    std::string text;
    for (const auto action : shown) {
        const auto relabelled  = std::ranges::find(labels, static_cast<act>(action), &std::pair<act, std::string>::first);
        text                  += fmt::format("{}{:<{}}  {}", text.empty() ? "" : "\n", keys_text(action), width, relabelled != labels.end() ? relabelled->second : keymap().actions[action].label);
    }
    return text;
}
}
