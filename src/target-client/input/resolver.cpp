#include "input/resolver.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>

namespace input {

resolver::resolver(keymap_compiled keymap)
    : m_keymap(std::move(keymap))
    , m_v_scope_active(m_keymap.scopes.size())
    , m_v_scope_pointer(m_keymap.scopes.size())
    , m_v_state_on(m_keymap.states.size())
    , m_v_scope_instance(m_keymap.scopes.size())
    , m_v_state_instance(m_keymap.states.size())
    , m_v_axis(m_keymap.actions.size()) {}

auto resolver::wz_down(source value) const -> bool {
    if (value.kind == source_kind::either)
        return std::ranges::any_of(k_either_keys[static_cast<size_t>(value.code)], [&](int16_t code) { return wz_down({source_kind::key, code}); });
    return std::ranges::binary_search(m_v_down, value);
}

auto resolver::wz_reaches(const keymap_compiled::entry& entry) const -> bool {
    const auto scope = m_keymap.actions[entry.action].scope;
    return wz_pointer(entry.keys.terminal) ? m_v_scope_pointer[scope] : m_v_scope_active[scope];
}

auto resolver::wz_typing(source value) const -> bool {
    const bool printable = value.kind == source_kind::key && ((value.code >= 32 && value.code <= 96) || value.code == 161 || value.code == 162 || (value.code >= 320 && value.code <= 336));
    return printable && !wz_down({source_kind::either, source::ctrl}) && !wz_down({source_kind::either, source::alt}) && !wz_down({source_kind::either, source::super});
}

auto resolver::count(int action, change_kind kind) const -> int {
    return static_cast<int>(std::ranges::count_if(m_v_changes, [&](const change& item) { return item.action == action && item.kind == kind; }));
}

auto resolver::wz_active(int action) const -> bool {
    for (size_t state = 0; state < m_v_state_on.size(); ++state)
        if (m_v_state_on[state] && m_keymap.states[state].action == action)
            return true;
    return false;
}

auto resolver::wz_armed(int action) const -> bool {
    return std::ranges::any_of(m_v_armed, [&](const armed& item) { return !item.wz_cancelled && m_keymap.entries[item.entry].action == action; });
}

auto resolver::axis(int action) const -> axis_value {
    const auto& shape  = m_keymap.actions[action].axis;
    const auto& state  = m_v_axis[action];
    const float factor = shape.sensitivity * (shape.wz_inverted ? -1.0f : 1.0f);
    return {std::copysign(std::pow(std::abs(state.linear), shape.exponent), state.linear) * factor, state.delta * factor};
}

auto resolver::set_state(int state, bool wz_on, uint64_t instance) -> void {
    if (m_v_state_on[state] == wz_on)
        return;
    m_v_state_on[state] = wz_on;
    if (wz_on)
        m_v_state_instance[state] = instance;
    const auto action = m_keymap.states[state].action;
    if (m_keymap.actions[action].kind == action_kind::continuous)
        m_v_changes.push_back({action, wz_on ? change_kind::started : change_kind::ended, m_v_state_instance[state]});
}

auto resolver::trigger(const keymap_compiled::entry& entry, uint64_t instance) -> void {
    if (entry.state < 0)
        m_v_changes.push_back({entry.action, change_kind::fired, instance});
    else if (entry.role == continuous_role::toggle)
        set_state(entry.state, !m_v_state_on[entry.state], instance);
    else
        set_state(entry.state, entry.role == continuous_role::start, instance);
}

auto resolver::refresh_scopes() -> void {
    const auto& scopes = m_keymap.scopes;
    const auto  count  = scopes.size();
    while (true) {
        std::vector<bool>     active(count), pointer(count), named(count);
        std::vector<uint64_t> instance(count);
        const auto            mark = [&](std::vector<bool>& set, int scope) {
            bool changed{};
            for (; scope >= 0 && !set[scope]; scope = scopes[scope].parent)
                set[scope] = changed = true;
            return changed;
        };
        for (const auto& request : m_v_requested) {
            if (!request.wz_hover && m_keymap.wz_hover_only(request.scope))
                continue;
            if (!named[request.scope]) {
                named[request.scope]    = true;
                instance[request.scope] = request.instance;
            }
            mark(active, request.scope);
            if (request.wz_hover)
                mark(pointer, request.scope);
        }
        for (bool changed = true; changed;) {
            changed = false;
            for (size_t state = 0; state < m_v_state_on.size(); ++state) {
                const auto& action = m_keymap.actions[m_keymap.states[state].action];
                if (m_v_state_on[state] && action.activates >= 0)
                    changed |= mark(active, action.activates) | mark(pointer, action.activates);
            }
        }
        std::vector<bool> blocked(count);
        for (size_t scope = 0; scope < count; ++scope)
            if (active[scope])
                for (const auto target : scopes[scope].blocks)
                    blocked[target] = true;
        for (size_t scope = 0; scope < count; ++scope) {
            for (int ancestor = static_cast<int>(scope); ancestor >= 0 && !blocked[scope]; ancestor = scopes[ancestor].parent)
                blocked[scope] = blocked[ancestor];
            if (blocked[scope])
                active[scope] = pointer[scope] = false;
        }

        // Out of reach, or a new instance of the scope or an ancestor: left and entered again.
        const auto gone = [&](int scope, bool wz_pointer_reach) {
            if (!(wz_pointer_reach ? pointer : active)[scope])
                return true;
            for (; scope >= 0; scope = scopes[scope].parent)
                if (m_v_scope_active[scope] && instance[scope] != m_v_scope_instance[scope])
                    return true;
            return false;
        };
        const auto scope_of = [&](int action) { return m_keymap.actions[action].scope; };
        // Held mouse buttons are captured: only a block ends them before release.
        const auto captured = [&](const keymap_compiled::entry& entry) {
            return entry.keys.terminal.kind == source_kind::mouse_button && !blocked[scope_of(entry.action)];
        };
        std::vector<int> held_states;
        const auto       erased  = std::erase_if(m_v_armed, [&](const armed& item) {
            const auto& entry = m_keymap.entries[item.entry];
            if (captured(entry) || !gone(scope_of(entry.action), wz_pointer(entry.keys.terminal)))
                return false;
            if (entry.wz_held())
                held_states.push_back(entry.state);
            return true;
        });
        bool             changed = erased > 0;
        for (int state = 0; state < static_cast<int>(m_v_state_on.size()); ++state) {
            if (!m_v_state_on[state])
                continue;
            const auto held = [&](auto&& also) {
                return std::ranges::any_of(m_v_armed, [&](const armed& item) {
                    const auto& entry = m_keymap.entries[item.entry];
                    return entry.wz_held() && entry.state == state && also(entry);
                });
            };
            const bool held_gone = std::ranges::contains(held_states, state) && !held([](const auto&) { return true; });
            if (held_gone || (gone(scope_of(m_keymap.states[state].action), false) && !held(captured))) {
                set_state(state, false, 0);
                changed = true;
            }
        }
        m_v_scope_active   = std::move(active);
        m_v_scope_pointer  = std::move(pointer);
        m_v_scope_instance = std::move(instance);
        if (!changed)
            return;
    }
}

auto resolver::advance(double time) -> void {
    for (auto& item : m_v_armed) {
        const auto& entry = m_keymap.entries[item.entry];
        if (item.wz_cancelled || entry.wz_held())
            continue;
        if (entry.when == gesture::hold && !item.wz_fired && time - item.since >= m_keymap.hold_seconds) {
            trigger(entry, item.instance);
            item.wz_fired = true;
        }
        for (; entry.when == gesture::repeat && m_keymap.repeat_interval > 0 && item.next_repeat <= time; item.next_repeat += m_keymap.repeat_interval)
            trigger(entry, item.instance);
    }
}

auto resolver::press(source value, double time) -> void {
    if (m_wz_text_capture && wz_typing(value))
        return;
    std::optional<source> fresh_either;
    if (value.kind != source_kind::wheel) {
        const auto position = std::ranges::lower_bound(m_v_down, value);
        if (position != m_v_down.end() && *position == value)
            return;
        if (const auto either = either_of(value); either && !wz_down(*either))
            fresh_either = either;
        m_v_down.insert(position, value);
    }
    const auto&      entries = m_keymap.entries;
    const auto       scope   = [&](int entry) { return m_keymap.actions[entries[entry].action].scope; };
    std::vector<int> candidates;
    for (int index = 0; index < static_cast<int>(entries.size()); ++index) {
        const auto& keys = entries[index].keys;
        if ((keys.terminal == value || keys.terminal == fresh_either) && wz_reaches(entries[index]) &&
            std::ranges::all_of(keys.modifiers, [&](source key) { return wz_down(key); }) && !std::ranges::contains(m_v_armed, index, &armed::entry))
            candidates.push_back(index);
    }
    // Maximal match, then on the same modifier keys inner scopes shadow outer ones and hovered scopes shadow the rest.
    const auto dominated = [&](int mine) {
        const auto& modifiers = entries[mine].keys.modifiers;
        return std::ranges::any_of(candidates, [&](int other) {
            const auto& other_modifiers = entries[other].keys.modifiers;
            if (other_modifiers.size() > modifiers.size())
                return std::ranges::includes(other_modifiers, modifiers);
            if (other_modifiers != modifiers || scope(other) == scope(mine))
                return false;
            if (m_keymap.wz_ancestor(scope(mine), scope(other)))
                return true;
            return !m_keymap.wz_ancestor(scope(other), scope(mine)) && m_v_scope_pointer[scope(other)] && !m_v_scope_pointer[scope(mine)];
        });
    };
    std::vector<int> winners;
    std::ranges::copy_if(candidates, std::back_inserter(winners), [&](int index) { return !dominated(index); });
    if (winners.empty())
        return;
    for (auto& item : m_v_armed) {
        const auto& entry = entries[item.entry];
        if (!entry.wz_held() && (entry.when == gesture::tap || entry.when == gesture::hold) && !item.wz_fired)
            item.wz_cancelled = true;
    }
    for (const auto index : winners) {
        const auto& entry    = entries[index];
        const auto  instance = m_v_scope_instance[scope(index)];
        m_v_armed.push_back({.entry = index, .since = time, .next_repeat = time + m_keymap.repeat_delay, .instance = instance});
        if (entry.wz_held())
            set_state(entry.state, true, instance);
        else if (entry.when == gesture::press || entry.when == gesture::repeat) {
            trigger(entry, instance);
            m_v_armed.back().wz_fired = true;
        }
    }
    refresh_scopes();
}

auto resolver::release(source value, double time) -> void {
    if (value.kind != source_kind::wheel) {
        const auto position = std::ranges::lower_bound(m_v_down, value);
        if (position == m_v_down.end() || *position != value)
            return;
        m_v_down.erase(position);
    }
    std::optional<source> gone_either;
    if (const auto either = either_of(value); either && !wz_down(*either))
        gone_either = either;
    const auto         ends = [&](source key) { return key == value || key == gone_either; };
    std::vector<armed> kept;
    std::vector<int>   held_states;
    for (const auto& item : m_v_armed) {
        const auto& entry    = m_keymap.entries[item.entry];
        const bool  terminal = ends(entry.keys.terminal);
        if (!terminal && !std::ranges::any_of(entry.keys.modifiers, ends)) {
            kept.push_back(item);
            continue;
        }
        if (entry.wz_held())
            held_states.push_back(entry.state);
        else if (terminal && !item.wz_cancelled && (entry.when == gesture::release || (entry.when == gesture::tap && time - item.since < m_keymap.hold_seconds)))
            trigger(entry, item.instance);
    }
    m_v_armed = std::move(kept);
    // A state turns off when the last of its held chords is released.
    for (const auto state : held_states)
        if (!std::ranges::any_of(m_v_armed, [&](const armed& item) { return m_keymap.entries[item.entry].wz_held() && m_keymap.entries[item.entry].state == state; }))
            set_state(state, false, 0);
    refresh_scopes();
}

auto resolver::lose_focus() -> void {
    m_v_armed.clear();
    m_v_down.clear();
    for (int state = 0; state < static_cast<int>(m_v_state_on.size()); ++state)
        set_state(state, false, 0);
    for (auto& state : m_v_axis)
        state = {.delta = state.delta};
    refresh_scopes();
}

auto resolver::update(std::span<const event> events, std::span<const scope_request> scopes, double now) -> void {
    m_v_changes.clear();
    for (auto& state : m_v_axis)
        state.delta = 0;
    m_v_requested.assign(scopes.begin(), scopes.end());
    refresh_scopes();
    for (const auto& item : events) {
        advance(item.time);
        if (std::holds_alternative<event::focus_lost>(item.what)) {
            lose_focus();
            continue;
        }
        if (const auto* button = std::get_if<event::button>(&item.what)) {
            if (button->wz_down)
                press(button->value, item.time);
            if (!button->wz_down || button->value.kind == source_kind::wheel)
                release(button->value, item.time);
            continue;
        }
        const auto&                                       movement = std::get<event::movement>(item.what);
        std::vector<const keymap_compiled::entry_motion*> targets;
        for (const auto& entry : m_keymap.motions)
            if (entry.source == movement.source && m_v_scope_pointer[m_keymap.actions[entry.action].scope])
                targets.push_back(&entry);
        for (const auto* target : targets) {
            const auto scope    = m_keymap.actions[target->action].scope;
            const bool shadowed = std::ranges::any_of(targets, [&](const auto* other) {
                const auto other_scope = m_keymap.actions[other->action].scope;
                return other_scope != scope && m_keymap.wz_ancestor(scope, other_scope);
            });
            if (!shadowed)
                m_v_axis[target->action].delta += movement.delta * target->scale;
        }
    }
    advance(now);

    const float dt = static_cast<float>(std::clamp(now - m_time, 0.0, 0.1));
    m_time         = now;
    std::vector<float> raw(m_keymap.actions.size());
    for (size_t state = 0; state < m_v_state_on.size(); ++state)
        if (m_v_state_on[state])
            raw[m_keymap.states[state].action] += m_keymap.states[state].scale;
    for (int action = 0; action < static_cast<int>(m_keymap.actions.size()); ++action) {
        const auto& declared = m_keymap.actions[action];
        if (declared.kind != action_kind::axis)
            continue;
        const auto& shape  = declared.axis;
        auto&       state  = m_v_axis[action];
        const float input  = std::clamp(raw[action], -1.0f, 1.0f);
        const float size   = std::abs(input);
        const float target = size <= shape.dead_zone ? 0.0f : std::copysign((size - shape.dead_zone) / (1 - shape.dead_zone), input);
        if (target != 0)
            state.linger = shape.linger;
        else if (state.linear != 0 && state.linger > 0) {
            state.linger -= dt;
            if (state.linger > 0)
                continue;
        }
        const bool  rising = target != 0 && std::abs(target) > std::abs(state.linear) && (state.linear == 0 || std::signbit(target) == std::signbit(state.linear));
        const float rate   = rising ? shape.rise : shape.fall;
        state.linear       = rate > 0 ? state.linear + std::clamp(target - state.linear, -rate * dt, rate * dt) : target;
    }
}
}
