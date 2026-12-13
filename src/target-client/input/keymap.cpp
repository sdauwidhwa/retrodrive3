#include "input/keymap.hpp"
#include "input/input_events.hpp"
#include <algorithm>
#include <array>
#include <fmt/format.h>
#include <functional>

namespace input {
namespace {
constexpr int k_key_code_count{349};

auto name_table() -> const std::vector<std::pair<std::string, source>>& {
    static const auto table = [] {
        std::vector<std::pair<std::string, source>> names;
        const auto                                  add = [&](source_kind kind, int count) {
            for (int16_t code = 0; code < count; ++code)
                if (source value{kind, code}; kind != source_kind::key || !::key_name(code).empty())
                    names.emplace_back(source_name(value), value);
        };
        add(source_kind::either, 4);
        add(source_kind::key, k_key_code_count);
        add(source_kind::mouse_button, 8);
        add(source_kind::wheel, 4);
        std::ranges::stable_sort(names, std::greater{}, [](const auto& item) { return item.first.size(); });
        return names;
    }();
    return table;
}

auto parse_sources(std::string_view text, std::vector<source>& out) -> bool {
    for (const auto& [name, value] : name_table()) {
        if (!text.starts_with(name))
            continue;
        const auto rest = text.substr(name.size());
        out.push_back(value);
        if (rest.empty() || (rest.front() == '+' && rest.size() > 1 && parse_sources(rest.substr(1), out)))
            return true;
        out.pop_back();
    }
    return false;
}
}

auto keymap_compiled::find_scope(std::string_view id) const -> int {
    const auto it = std::ranges::find(scopes, id, &scope::id);
    return it == scopes.end() ? -1 : static_cast<int>(it - scopes.begin());
}

auto keymap_compiled::find_action(std::string_view id) const -> int {
    const auto it = std::ranges::find(actions, id, &action::id);
    return it == actions.end() ? -1 : static_cast<int>(it - actions.begin());
}

auto keymap_compiled::wz_ancestor(int ancestor, int scope) const -> bool {
    for (; scope >= 0; scope = scopes[scope].parent)
        if (scope == ancestor)
            return true;
    return false;
}

auto keymap_compiled::wz_coactive(int a, int b) const -> bool {
    for (int x = a; x >= 0; x = scopes[x].parent)
        for (int y = b; y >= 0; y = scopes[y].parent) {
            if (x != y && scopes[x].exclusive_group >= 0 && scopes[x].exclusive_group == scopes[y].exclusive_group)
                return false;
            if (std::ranges::contains(scopes[x].blocks, y) || std::ranges::contains(scopes[y].blocks, x))
                return false;
        }
    return true;
}

auto keymap_compiled::wz_activated(int scope) const -> bool {
    for (; scope >= 0; scope = scopes[scope].parent)
        if (std::ranges::contains(actions, scope, &action::activates))
            return true;
    return false;
}

auto keymap_compiled::wz_hover_only(int scope) const -> bool {
    for (; scope >= 0; scope = scopes[scope].parent)
        if (scopes[scope].wz_hover_only)
            return true;
    return false;
}

auto keymap_compiled::wz_pointer_coactive(int a, int b) const -> bool {
    if (!wz_coactive(a, b))
        return false;
    if (wz_ancestor(a, b) || wz_ancestor(b, a) || wz_activated(a) || wz_activated(b))
        return true;
    // Below their lowest common ancestor the two scopes lie in different child subtrees.
    int common = a;
    while (common >= 0 && !wz_ancestor(common, b))
        common = scopes[common].parent;
    return common >= 0 && !scopes[common].wz_hover_one_child;
}

auto keymap_compiled::chords(int action) const -> std::vector<const entry*> {
    std::vector<const entry*> out;
    for (const auto& item : entries)
        if (item.action == action)
            out.push_back(&item);
    return out;
}

auto compile(const schema& declarations, const keymap& settings) -> keymap_compiled {
    keymap_compiled out{.hold_seconds = settings.hold_seconds, .repeat_delay = settings.repeat_delay, .repeat_interval = settings.repeat_interval};
    const auto      report = [&](issue_kind kind, std::vector<std::string> actions, std::string text) {
        if (!std::ranges::any_of(out.issues, [&](const issue& old) { return old.kind == kind && old.actions == actions && old.text == text; }))
            out.issues.push_back({kind, std::move(actions), std::move(text)});
    };

    std::vector<std::string_view> groups;
    for (const auto& declared : declarations.scopes) {
        auto& scope              = out.scopes.emplace_back(declared.id);
        scope.wz_hover_only      = declared.wz_hover_only;
        scope.wz_hover_one_child = declared.wz_hover_one_child;
        if (declared.exclusive_group.empty())
            continue;
        auto group = std::ranges::find(groups, declared.exclusive_group);
        if (group == groups.end())
            group = groups.insert(group, declared.exclusive_group);
        scope.exclusive_group = static_cast<int>(group - groups.begin());
    }
    for (size_t index = 0; index < declarations.scopes.size(); ++index) {
        const auto& declared = declarations.scopes[index];
        auto&       scope    = out.scopes[index];
        if (!declared.parent.empty() && (scope.parent = out.find_scope(declared.parent)) < 0)
            report(issue_kind::unknown_scope, {}, fmt::format("Scope {} has an unknown parent {}", declared.id, declared.parent));
        for (const auto& blocked : declared.blocks)
            if (const auto target = out.find_scope(blocked); target >= 0)
                scope.blocks.push_back(target);
            else
                report(issue_kind::unknown_scope, {}, fmt::format("Scope {} blocks an unknown scope {}", declared.id, blocked));
    }
    for (auto& scope : out.scopes) {
        for (int parent = scope.parent; parent >= 0; parent = out.scopes[parent].parent)
            if (++scope.depth > static_cast<int>(out.scopes.size())) {
                report(issue_kind::unknown_scope, {}, fmt::format("Scope {} is its own ancestor", scope.id));
                scope.parent = -1;
                scope.depth  = 0;
                break;
            }
    }

    std::vector<const binding*> bindings;
    for (const auto& declared : declarations.actions) {
        const auto override = settings.overrides.find(declared.id);
        bindings.push_back(override == settings.overrides.end() ? &declared.defaults : &override->second);
        auto& action = out.actions.emplace_back(declared.id, declared.label, declared.kind);
        action.hint  = declared.hint;
        action.axis  = bindings.back()->axis;
        if (!declared.scope.empty() && (action.scope = out.find_scope(declared.scope)) < 0)
            report(issue_kind::unknown_scope, {declared.id}, fmt::format("{} is in an unknown scope {}", declared.id, declared.scope));
        if (declared.activates.empty())
            continue;
        if (declared.kind != action_kind::continuous)
            report(issue_kind::invalid_binding, {declared.id}, fmt::format("{} activates a scope but is not continuous", declared.id));
        else if ((action.activates = out.find_scope(declared.activates)) < 0)
            report(issue_kind::unknown_scope, {declared.id}, fmt::format("{} activates an unknown scope {}", declared.id, declared.activates));
    }

    // The plain chords of every action with references followed: every entry of a once action and
    // the held entries of a continuous one. A reference into a cycle contributes nothing.
    enum class visit : uint8_t { fresh,
                                 open,
                                 done };
    std::vector<visit>              visits(bindings.size());
    std::vector<std::vector<chord>> resolved(bindings.size());
    const auto                      target_of = [&](int index, const binding::entry& entry) -> std::optional<int> {
        if (std::holds_alternative<chord>(entry.trigger))
            return std::nullopt;
        const auto& id     = std::get<std::string>(entry.trigger);
        const auto  target = out.find_action(id);
        if (target < 0)
            report(issue_kind::unknown_reference, {out.actions[index].id}, fmt::format("{} references an unknown action {}", out.actions[index].id, id));
        else if (out.actions[target].kind == action_kind::axis)
            report(issue_kind::invalid_binding, {out.actions[index].id}, fmt::format("{} references the axis {}", out.actions[index].id, id));
        else
            return target;
        return -1;
    };
    const std::function<void(int)> resolve = [&](int index) {
        if (visits[index] != visit::fresh) {
            if (visits[index] == visit::open)
                report(issue_kind::reference_cycle, {out.actions[index].id}, fmt::format("{} references itself through a cycle", out.actions[index].id));
            return;
        }
        visits[index] = visit::open;
        for (const auto& entry : bindings[index]->entries) {
            if (entry.role != continuous_role::held)
                continue;
            const auto target = target_of(index, entry);
            if (!target) {
                resolved[index].push_back(std::get<chord>(entry.trigger));
                continue;
            }
            if (*target < 0)
                continue;
            resolve(*target);
            if (visits[*target] != visit::open)
                resolved[index].append_range(resolved[*target]);
        }
        visits[index] = visit::done;
    };

    for (int index = 0; index < static_cast<int>(bindings.size()); ++index) {
        resolve(index);
        const auto& action  = out.actions[index];
        const auto& binding = *bindings[index];
        if (action.scope < 0)
            continue;
        const auto invalid = [&](std::string_view why) { report(issue_kind::invalid_binding, {action.id}, fmt::format("{}: {}", action.id, why)); };
        const auto emit    = [&](const binding::entry& entry, int state) {
            std::vector<chord> chords;
            if (const auto target = target_of(index, entry); !target)
                chords.push_back(std::get<chord>(entry.trigger));
            else if (*target >= 0)
                chords = resolved[*target];
            const bool forced = state >= 0 && entry.role != continuous_role::held;
            for (auto& keys : chords) {
                std::ranges::sort(keys.modifiers);
                keys.modifiers.erase(std::ranges::unique(keys.modifiers).begin(), keys.modifiers.end());
                const auto text = chord_text(keys);
                if (state < 0 && entry.role != continuous_role::held)
                    invalid(fmt::format("{} has a continuous role but the action is once", text));
                else if (state >= 0 && entry.role == continuous_role::held && entry.when != gesture::press)
                    invalid(fmt::format("{} is held and takes no gesture", text));
                else if (forced && entry.when == gesture::repeat)
                    invalid(fmt::format("{} cannot repeat a continuous role", text));
                else if (std::ranges::binary_search(keys.modifiers, keys.terminal))
                    invalid(fmt::format("{} has its terminal key among its modifier keys", text));
                else if (std::ranges::any_of(keys.modifiers, [](source key) { return key.kind == source_kind::wheel; }))
                    invalid(fmt::format("{} holds a wheel step", text));
                else if (keys.terminal.kind == source_kind::wheel && (entry.when == gesture::hold || (state >= 0 && entry.role == continuous_role::held)))
                    invalid(fmt::format("{} holds a wheel step", text));
                else
                    out.entries.push_back({index, state, std::move(keys), entry.role, entry.when});
            }
        };
        const auto add_state = [&](float scale) {
            out.states.push_back({index, scale});
            return static_cast<int>(out.states.size()) - 1;
        };
        if (action.kind == action_kind::axis) {
            if (!binding.entries.empty())
                invalid("an axis is bound through terms");
            for (const auto& term : binding.terms) {
                const auto state = add_state(term.scale);
                for (const auto& entry : term.entries)
                    emit(entry, state);
            }
        } else {
            if (!binding.terms.empty() || !binding.motions.empty())
                invalid("only axes have terms and motion");
            const auto state = action.kind == action_kind::continuous ? add_state(1) : -1;
            for (const auto& entry : binding.entries)
                emit(entry, state);
        }
        if (action.kind == action_kind::axis)
            for (const auto& item : binding.motions)
                out.motions.push_back({index, item.source, item.scale});
    }

    // Compatible pairs on one chord: tap, hold and a scope layer, each at most once.
    const auto category = [&](const keymap_compiled::entry& entry) -> int {
        if (entry.wz_held())
            return out.actions[entry.action].activates >= 0 ? 3 : 0;
        return entry.when == gesture::tap ? 1 : entry.when == gesture::hold ? 2
                                                                            : 0;
    };
    const auto check_pair = [&](int action_a, int action_b, std::string_view what, bool compatible, bool pointer) {
        const auto scope_a = out.actions[action_a].scope, scope_b = out.actions[action_b].scope;
        if (pointer ? !out.wz_pointer_coactive(scope_a, scope_b) : !out.wz_coactive(scope_a, scope_b))
            return;
        if (scope_a != scope_b && (out.wz_ancestor(scope_a, scope_b) || out.wz_ancestor(scope_b, scope_a))) {
            const auto [inner, outer] = out.scopes[scope_a].depth > out.scopes[scope_b].depth ? std::pair{action_a, action_b} : std::pair{action_b, action_a};
            report(issue_kind::shadow, {out.actions[inner].id, out.actions[outer].id}, fmt::format("{} overrides {} on {}", out.actions[inner].id, out.actions[outer].id, what));
        } else if (!pointer && !out.wz_pointer_coactive(scope_a, scope_b) && (out.wz_hover_only(scope_a) || out.wz_hover_only(scope_b))) {
            const auto [hovered, other] = out.wz_hover_only(scope_a) ? std::pair{action_a, action_b} : std::pair{action_b, action_a};
            report(issue_kind::shadow, {out.actions[hovered].id, out.actions[other].id}, fmt::format("{} overrides {} on {} while hovered", out.actions[hovered].id, out.actions[other].id, what));
        } else if (!compatible)
            report(issue_kind::conflict, {out.actions[action_a].id, out.actions[action_b].id}, fmt::format("{} and {} both use {}", out.actions[action_a].id, out.actions[action_b].id, what));
    };
    for (size_t i = 0; i < out.entries.size(); ++i)
        for (size_t j = i + 1; j < out.entries.size(); ++j) {
            const auto &a = out.entries[i], &b = out.entries[j];
            // Several held bindings of one state on a chord are harmless; anything else on one chord is checked.
            if (a.keys != b.keys || (a.state == b.state && a.state >= 0 && a.wz_held() && b.wz_held()) || (a.action == b.action && a.state < 0))
                continue;
            const auto category_a = category(a), category_b = category(b);
            check_pair(a.action, b.action, chord_text(a.keys), category_a && category_b && category_a != category_b, wz_pointer(a.keys.terminal));
        }
    for (size_t i = 0; i < out.motions.size(); ++i)
        for (size_t j = i + 1; j < out.motions.size(); ++j)
            if (out.motions[i].source == out.motions[j].source && out.motions[i].action != out.motions[j].action)
                check_pair(out.motions[i].action, out.motions[j].action, motion_name(out.motions[i].source), false, true);
    return out;
}

auto source_name(source value) -> std::string {
    constexpr std::array k_wheel{"WhlUp", "WhlDn", "WhlL", "WhlR"};
    constexpr std::array k_either{"Ctrl", "Shift", "Alt", "Super"};
    constexpr std::array k_mouse{"LMB", "RMB", "MMB"};
    const auto           code = static_cast<size_t>(value.code);
    switch (value.kind) {
    case source_kind::key:
        if (const auto name = ::key_name(value.code); !name.empty())
            return std::string{name};
        return fmt::format("Key{}", value.code);
    case source_kind::mouse_button:
        return code < k_mouse.size() ? k_mouse[code] : fmt::format("M{}", code + 1);
    case source_kind::wheel:
        return code < k_wheel.size() ? k_wheel[code] : "Whl?";
    case source_kind::either:
        return code < k_either.size() ? k_either[code] : "Either?";
    }
    return "?";
}

auto chord_text(const chord& value) -> std::string {
    std::string text;
    for (const auto key : value.modifiers)
        text += source_name(key) + "+";
    return text + source_name(value.terminal);
}

auto chord_parse(std::string_view text) -> std::optional<chord> {
    std::vector<source> sources;
    if (!parse_sources(text, sources))
        return std::nullopt;
    chord out{.terminal = sources.back()};
    sources.pop_back();
    std::ranges::sort(sources);
    sources.erase(std::ranges::unique(sources).begin(), sources.end());
    out.modifiers = std::move(sources);
    return out;
}

auto wz_pointer(source value) -> bool {
    return value.kind == source_kind::mouse_button || value.kind == source_kind::wheel;
}

auto either_of(source value) -> std::optional<source> {
    if (value.kind != source_kind::key)
        return std::nullopt;
    for (size_t index = 0; index < k_either_keys.size(); ++index)
        if (std::ranges::contains(k_either_keys[index], value.code))
            return source{source_kind::either, static_cast<int16_t>(index)};
    return std::nullopt;
}

auto keys_text(const keymap_compiled& keymap, int action) -> std::string {
    std::vector<std::string> texts;
    for (const auto* entry : keymap.chords(action)) {
        auto text = chord_text(entry->keys);
        if (!entry->wz_held() && entry->when == gesture::hold)
            text = "Hold " + text;
        if (!std::ranges::contains(texts, text))
            texts.push_back(std::move(text));
    }
    for (const auto& item : keymap.motions)
        if (item.action == action) {
            std::string text = item.source == motion::wheel_x || item.source == motion::wheel_y ? "Wheel" : "Mouse";
            if (!std::ranges::contains(texts, text))
                texts.push_back(std::move(text));
        }
    std::string out;
    for (const auto& text : texts)
        out += (out.empty() ? "" : "/") + text;
    return out;
}

namespace {
constexpr std::array k_role_words{"", "start", "end", "toggle"};
constexpr std::array k_gesture_words{"", "release", "tap", "hold", "repeat"};
constexpr std::array k_motion_words{"MouseX", "MouseY", "WheelX", "WheelY"};
}

auto entry_text(const binding::entry& value) -> std::string {
    std::string text;
    for (const std::string_view word : {std::string_view{k_role_words[static_cast<size_t>(value.role)]}, std::string_view{k_gesture_words[static_cast<size_t>(value.when)]}})
        if (!word.empty())
            text.append(word).append(" ");
    if (const auto* keys = std::get_if<chord>(&value.trigger))
        return text + chord_text(*keys);
    return text + "=" + std::get<std::string>(value.trigger);
}

auto entry_parse(std::string_view text) -> std::optional<binding::entry> {
    binding::entry out;
    while (true) {
        const auto space = text.find(' ');
        if (space == std::string_view::npos)
            break;
        const auto word = text.substr(0, space);
        text            = text.substr(space + 1);
        if (const auto role = std::ranges::find(k_role_words, word); !word.empty() && role != k_role_words.end())
            out.role = static_cast<continuous_role>(role - k_role_words.begin());
        else if (const auto when = std::ranges::find(k_gesture_words, word); !word.empty() && when != k_gesture_words.end())
            out.when = static_cast<gesture>(when - k_gesture_words.begin());
        else if (!word.empty())
            return std::nullopt;
    }
    if (text.starts_with('=') && text.size() > 1) {
        out.trigger = std::string{text.substr(1)};
        return out;
    }
    const auto keys = chord_parse(text);
    if (!keys)
        return std::nullopt;
    out.trigger = *keys;
    return out;
}

auto motion_name(motion value) -> std::string_view {
    return k_motion_words[static_cast<size_t>(value)];
}

auto motion_parse(std::string_view text) -> std::optional<motion> {
    const auto found = std::ranges::find(k_motion_words, text);
    if (found == k_motion_words.end())
        return std::nullopt;
    return static_cast<motion>(found - k_motion_words.begin());
}
}
