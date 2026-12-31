#include "input/game_actions.hpp"
#include "input/keymap_file.hpp"
#include "input/resolver.hpp"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <fmt/format.h>
#include <source_location>

using namespace input;

namespace {
int failures{};

auto check(bool ok, std::string_view what, std::source_location where = std::source_location::current()) -> void {
    if (ok)
        return;
    ++failures;
    fmt::print("FAILED line {}: {}\n", where.line(), what);
}

auto keys(std::string_view text) -> chord {
    const auto parsed = chord_parse(text);
    if (!parsed) {
        fmt::print("Unparsable chord {}\n", text);
        std::exit(2);
    }
    return *parsed;
}

auto on(std::string_view text, gesture when = gesture::press) -> binding::entry { return {keys(text), continuous_role::held, when}; }
auto force(continuous_role role, std::string_view text, gesture when = gesture::press) -> binding::entry { return {keys(text), role, when}; }
auto ref(std::string id, gesture when = gesture::press) -> binding::entry { return {std::move(id), continuous_role::held, when}; }
auto bind(std::initializer_list<binding::entry> entries) -> binding { return {.entries = entries}; }

auto count(const keymap_compiled& compiled, issue_kind kind) -> size_t { return std::ranges::count(compiled.issues, kind, &issue::kind); }
auto errors(const keymap_compiled& compiled) -> size_t { return std::ranges::count_if(compiled.issues, &issue::wz_error); }

struct harness {
    resolver           input;
    double             time{};
    std::vector<event> pending;

    explicit harness(const schema& declarations, const keymap& settings = {})
        : input(compile(declarations, settings)) {}
    auto action(std::string_view id) const -> int {
        const auto index = input.keymap().find_action(id);
        if (index < 0) {
            fmt::print("Unknown action {}\n", id);
            std::exit(2);
        }
        return index;
    }
    auto button(std::string_view name, bool wz_down, double after) -> void {
        time += after;
        pending.push_back({
            time,
            event::button{keys(name).terminal, wz_down}
        });
    }
    auto press(std::string_view name, double after = 0.01) -> void { button(name, true, after); }
    auto release(std::string_view name, double after = 0.01) -> void { button(name, false, after); }
    auto move(motion source, float delta) -> void { pending.push_back({
        time,
        event::movement{source, delta}
 }); }
    auto lose_focus() -> void { pending.push_back({time, event::focus_lost{}}); }
    auto request(std::string_view id, uint64_t instance = 0, bool wz_hover = true) const -> scope_request {
        return {input.keymap().find_scope(id), instance, wz_hover};
    }
    auto frame(std::vector<scope_request> requests, double after = 0.016) -> void {
        time += after;
        input.update(pending, requests, time);
        pending.clear();
    }
    // Plain scope lists reach keys and the pointer alike.
    auto frame(std::initializer_list<std::string_view> scopes, double after = 0.016) -> void {
        std::vector<scope_request> requests;
        for (const auto id : scopes)
            requests.push_back(request(id));
        frame(std::move(requests), after);
    }
    auto changed(std::string_view id, resolver::change_kind kind) const -> std::optional<uint64_t> {
        for (const auto& item : input.changes())
            if (item.action == action(id) && item.kind == kind)
                return item.instance;
        return std::nullopt;
    }
    auto fired(std::string_view id) const -> int { return input.count(action(id), resolver::change_kind::fired); }
    auto started(std::string_view id) const -> int { return input.count(action(id), resolver::change_kind::started); }
    auto ended(std::string_view id) const -> int { return input.count(action(id), resolver::change_kind::ended); }
    auto active(std::string_view id) const -> bool { return input.wz_active(action(id)); }
    auto value(std::string_view id) const -> resolver::axis_value { return input.axis(action(id)); }
};

auto test_chord_text() -> void {
    check(chord_text(keys("Shift+Ctrl+W")) == "Ctrl+Shift+W", "either keys are sorted first");
    check(chord_text(keys("Ctrl+Num+")) == "Ctrl+Num+", "a plus inside a key name parses");
    check(chord_text(keys("Num++M4")) == "Num++M4", "a plus key can be a modifier key");
    check(chord_text(keys("M4+F10")) == "M4+F10", "longer names win");
    check(chord_text(keys("LCtrl+RMB")) == "LCtrl+RMB", "short names");
    check(!chord_parse("Ctrl+") && !chord_parse("Nope"), "bad chords are rejected");
}

auto test_maximal_match() -> void {
    schema declarations{
        .scopes  = {{"s"}},
        .actions = {{.id = "ab", .scope = "s", .defaults = bind({on("A+B+X")})}, {.id = "ac", .scope = "s", .defaults = bind({on("A+C+X")})}, {.id = "x", .scope = "s", .defaults = bind({on("X")})}}
    };
    {
        harness test(declarations);
        for (const auto key : {"A", "B", "C", "X"})
            test.press(key);
        test.frame({"s"});
        check(test.fired("ab") == 1 && test.fired("ac") == 1 && test.fired("x") == 0, "both unrelated maximal chords fire, the plain key does not");
    }
    declarations.actions.push_back({.id = "abc", .scope = "s", .defaults = bind({on("A+B+C+X")})});
    harness test(declarations);
    for (const auto key : {"A", "B", "C", "X"})
        test.press(key);
    test.frame({"s"});
    check(test.fired("abc") == 1 && test.fired("ab") == 0 && test.fired("ac") == 0, "the containing chord wins");
}

auto gameplay_scopes() -> std::vector<scope_declaration> {
    return {
        {.id = "app"},
        {.id = "gameplay", .parent = "app"},
        {.id = "walker", .parent = "gameplay", .exclusive_group = "mode"},
        {.id = "pilot", .parent = "gameplay", .exclusive_group = "mode"},
        {.id = "menu", .parent = "app", .blocks = {"gameplay"}},
    };
}

auto test_modifier_chord_across_scopes() -> void {
    const schema declarations{
        .scopes  = gameplay_scopes(),
        .actions = {
                    {.id = "save", .scope = "gameplay", .defaults = bind({on("Ctrl+S")})},
                    {.id = "walker.back", .scope = "walker", .kind = action_kind::continuous, .defaults = bind({on("S")})},
                    {.id = "pilot.back", .scope = "pilot", .kind = action_kind::continuous, .defaults = bind({on("S")})},
                    }
    };
    harness test(declarations);
    check(errors(test.input.keymap()) == 0, "exclusive modes do not conflict");
    test.press("LCtrl");
    test.press("S");
    test.frame({"walker"});
    check(test.fired("save") == 1 && !test.active("walker.back"), "Ctrl+S saves instead of walking back");
    test.release("LCtrl");
    test.frame({"walker"});
    check(!test.active("walker.back"), "releasing the modifier key does not start the plain binding");
    test.release("S");
    test.press("S");
    test.frame({"walker"});
    check(test.active("walker.back") && !test.active("pilot.back"), "S alone walks back in the active mode only");
    test.release("S");
    test.press("RCtrl");
    test.press("S");
    test.frame({"walker"});
    check(test.fired("save") == 1, "Ctrl matches the right key too");
}

auto test_references() -> void {
    const schema declarations{
        .scopes  = gameplay_scopes(),
        .actions = {
                    {.id = "general.up", .kind = action_kind::continuous, .defaults = bind({on("W")})},
                    {.id = "general.down", .kind = action_kind::continuous, .defaults = bind({on("S")})},
                    {.id = "walker.forward", .scope = "walker", .kind = action_kind::continuous, .defaults = bind({ref("general.up")})},
                    {.id = "pilot.pitch", .scope = "pilot", .kind = action_kind::axis, .defaults = {.terms = {{1, {ref("general.up")}}, {-1, {ref("general.down")}}}}},
                    {.id = "menu.up", .scope = "menu", .defaults = bind({ref("general.up", gesture::repeat)})},
                    }
    };
    keymap settings;
    settings.overrides["general.up"] = bind({on("Up")});
    harness test(declarations, settings);
    check(errors(test.input.keymap()) == 0, "references across blocked and exclusive scopes do not conflict");
    test.press("W");
    test.frame({"walker"});
    check(!test.active("walker.forward"), "the old key no longer walks");
    test.release("W");
    test.press("Up");
    test.frame({"walker"});
    check(test.active("walker.forward"), "rebinding general.up moves the walker");
    test.release("Up");
    test.press("Up");
    test.frame({"pilot"});
    check(test.value("pilot.pitch").value == 1, "and pitches the vessel");
    test.release("Up");
    test.press("S");
    test.frame({"pilot"});
    check(test.value("pilot.pitch").value == -1, "the negative term");
    test.release("S");
    test.press("Up");
    test.frame({"walker", "menu"});
    check(test.fired("menu.up") == 1 && !test.active("walker.forward"), "the menu blocks gameplay");

    const schema broken{
        .scopes  = {{"s"}},
        .actions = {
                    {.id = "a", .scope = "s", .defaults = bind({ref("b")})},
                    {.id = "b", .scope = "s", .defaults = bind({ref("a")})},
                    {.id = "c", .scope = "s", .defaults = bind({ref("missing")})},
                    {.id = "d", .scope = "nowhere"},
                    }
    };
    const auto compiled = compile(broken, {});
    check(count(compiled, issue_kind::reference_cycle) == 1, "a cycle is reported once");
    check(count(compiled, issue_kind::unknown_reference) == 1, "an unknown reference is reported");
    check(count(compiled, issue_kind::unknown_scope) == 1, "an unknown scope is reported");
}

auto magazine_schema() -> schema {
    return {
        .scopes  = {{.id = "weapon"}, {.id = "weapon.magazine", .parent = "weapon"}},
        .actions = {
                    {.id = "reload", .scope = "weapon", .defaults = bind({on("R", gesture::tap)})},
                    {.id = "inspect", .scope = "weapon", .defaults = bind({on("R", gesture::hold)})},
                    {.id = "magazine_layer", .scope = "weapon", .kind = action_kind::continuous, .defaults = bind({on("R")}), .activates = "weapon.magazine"},
                    {.id = "slot_1", .scope = "weapon", .defaults = bind({on("1")})},
                    {.id = "magazine_1", .scope = "weapon.magazine", .defaults = bind({on("1")})},
                    }
    };
}

auto test_stateful_reload() -> void {
    harness     test(magazine_schema());
    const auto& compiled = test.input.keymap();
    check(errors(compiled) == 0 && count(compiled, issue_kind::shadow) == 1, "tap, hold and a layer share R; the layer shadows slot keys");
    test.press("R");
    test.release("R", 0.1);
    test.frame({"weapon"});
    check(test.fired("reload") == 1 && test.fired("inspect") == 0, "tap reloads");

    test.press("R");
    test.frame({"weapon"}, 0.4);
    check(test.fired("inspect") == 1 && test.input.wz_scope_active(compiled.find_scope("weapon.magazine")), "holding inspects and opens the magazine layer");
    test.release("R");
    test.frame({"weapon"});
    check(test.fired("reload") == 0 && !test.input.wz_scope_active(compiled.find_scope("weapon.magazine")), "releasing a hold does not reload");

    test.press("R");
    test.press("1", 0.05);
    test.release("1", 0.05);
    test.frame({"weapon"});
    check(test.fired("magazine_1") == 1 && test.fired("slot_1") == 0, "R+1 selects magazine 1");
    test.release("R", 0.5);
    test.frame({"weapon"});
    check(test.fired("reload") == 0 && test.fired("inspect") == 0, "selecting a magazine cancels tap and hold");
    test.press("1");
    test.frame({"weapon"});
    check(test.fired("slot_1") == 1 && test.fired("magazine_1") == 0, "1 alone selects a weapon slot");
}

auto test_conflicts() -> void {
    const schema declarations{
        .scopes  = {{.id = "app", .wz_hover_one_child = true}, {.id = "a", .parent = "app"}, {.id = "b", .parent = "app"}, {.id = "panel", .parent = "app", .wz_hover_only = true}},
        .actions = {
                    {.id = "timeline", .scope = "app", .defaults = bind({on("F8")})},
                    {.id = "walker", .scope = "app", .defaults = bind({on("F8")})},
                    {.id = "tap", .scope = "app", .defaults = bind({on("F9", gesture::tap)})},
                    {.id = "hold", .scope = "app", .defaults = bind({on("F9", gesture::hold)})},
                    {.id = "in_a", .scope = "a", .defaults = bind({on("G")})},
                    {.id = "in_b", .scope = "b", .defaults = bind({on("G")})},
                    {.id = "close", .scope = "a", .defaults = bind({on("Esc")})},
                    {.id = "menu", .scope = "app", .defaults = bind({on("Esc")})},
                    {.id = "cruise", .scope = "app", .kind = action_kind::continuous, .defaults = bind({force(continuous_role::start, "K", gesture::tap), force(continuous_role::end, "K", gesture::tap)})},
                    {.id = "wheel_held", .scope = "app", .kind = action_kind::continuous, .defaults = bind({on("WhlUp")})},
                    {.id = "held_tap", .scope = "app", .kind = action_kind::continuous, .defaults = bind({on("H", gesture::tap)})},
                    {.id = "once_start", .scope = "app", .defaults = bind({force(continuous_role::start, "J")})},
                    {.id = "panel_g", .scope = "panel", .defaults = bind({on("G")})},
                    {.id = "panel_click", .scope = "panel", .defaults = bind({on("LMB")})},
                    {.id = "a_click", .scope = "a", .defaults = bind({on("LMB")})},
                    }
    };
    const auto compiled  = compile(declarations, {});
    const auto has_issue = [&](issue_kind kind, std::string_view first, std::string_view second) {
        return std::ranges::any_of(compiled.issues, [&](const issue& item) { return item.kind == kind && std::ranges::contains(item.actions, first) && std::ranges::contains(item.actions, second); });
    };
    check(has_issue(issue_kind::conflict, "timeline", "walker"), "F8 twice in one scope conflicts");
    check(!has_issue(issue_kind::conflict, "tap", "hold"), "tap and hold share a key");
    check(has_issue(issue_kind::conflict, "in_a", "in_b"), "sibling scopes that may be active together conflict");
    check(has_issue(issue_kind::shadow, "close", "menu"), "an inner scope shadows its parent");
    check(has_issue(issue_kind::shadow, "panel_g", "in_a") && !has_issue(issue_kind::conflict, "panel_g", "in_a"), "a hover-only scope shadows other scopes while hovered");
    check(!has_issue(issue_kind::conflict, "panel_click", "a_click"), "mouse buttons under a one-child hover scope never meet");
    auto branching = declarations;
    branching.scopes.push_back({.id = "a.left", .parent = "a"});
    branching.scopes.push_back({.id = "a.right", .parent = "a"});
    branching.actions.push_back({.id = "left_click", .scope = "a.left", .defaults = bind({on("MMB")})});
    branching.actions.push_back({.id = "right_click", .scope = "a.right", .defaults = bind({on("MMB")})});
    check(count(compile(branching, {}), issue_kind::conflict) == 4, "children of a branching hover chain may meet");
    check(has_issue(issue_kind::conflict, "cruise", "cruise"), "start and end on one tap need a toggle instead");
    check(count(compiled, issue_kind::invalid_binding) == 3, "a held wheel step, a gesture on a held binding and a role on a once action are invalid");
    check(count(compiled, issue_kind::conflict) == 3, "no other conflicts");
}

auto test_continuous() -> void {
    const schema declarations{
        .scopes  = {{"s"}, {"other"}},
        .actions = {
                    {.id = "walk", .scope = "s", .kind = action_kind::continuous, .defaults = bind({on("W"), on("Up")})},
                    {.id = "precise", .scope = "s", .kind = action_kind::continuous, .defaults = bind({on("Ctrl+E")})},
                    {.id = "cruise", .scope = "s", .kind = action_kind::continuous, .defaults = bind({on("V"), force(continuous_role::start, "C", gesture::tap), force(continuous_role::end, "X")})},
                    {.id = "crouch", .scope = "s", .kind = action_kind::continuous, .defaults = bind({force(continuous_role::toggle, "Z")})},
                    }
    };
    harness test(declarations);
    check(errors(test.input.keymap()) == 0, "continuous declarations are valid");
    test.press("W");
    test.press("Up");
    test.release("W");
    test.frame({"s"});
    check(test.active("walk") && test.started("walk") == 1 && test.ended("walk") == 0, "another held binding keeps it on");
    test.release("Up");
    test.frame({"s"});
    check(!test.active("walk") && test.ended("walk") == 1, "it ends with the last binding");
    test.press("W");
    test.release("W");
    test.frame({"s"});
    const auto changes = test.input.changes();
    check(changes.size() == 2 && changes[0].kind == resolver::change_kind::started && changes[1].kind == resolver::change_kind::ended, "a press inside one frame still starts and ends");

    test.press("LCtrl");
    test.press("E");
    test.release("LCtrl");
    test.frame({"s"});
    check(!test.active("precise") && test.ended("precise") == 1, "releasing a modifier key releases the chord");
    test.press("LCtrl");
    test.frame({"s"});
    check(!test.active("precise"), "pressing it again does not restart the chord");
    test.release("LCtrl");
    test.release("E");

    test.press("C");
    test.release("C");
    test.frame({"s"});
    check(test.active("cruise"), "a forced start latches");
    test.press("V");
    test.frame({"s"});
    check(test.started("cruise") == 0, "holding while on changes nothing");
    test.release("V");
    test.frame({"s"});
    check(!test.active("cruise"), "the last held release ends it");
    test.press("C");
    test.release("C");
    test.press("X");
    test.frame({"s"});
    check(!test.active("cruise") && test.started("cruise") == 1 && test.ended("cruise") == 1, "a forced end ends it");
    test.release("X");
    test.press("C");
    test.release("C");
    test.frame({"s"});
    test.frame({"other"});
    check(!test.active("cruise") && test.ended("cruise") == 1, "leaving the scope ends a latched state");

    test.press("Z");
    test.release("Z");
    test.frame({"s"});
    check(test.active("crouch"), "toggle on");
    test.press("Z");
    test.frame({"s"});
    check(!test.active("crouch"), "toggle off");
}

auto test_focus_loss() -> void {
    const schema declarations{
        .scopes  = {{"s"}                                                                                     },
        .actions = {
                    {.id = "walk", .scope = "s", .kind = action_kind::continuous, .defaults = bind({on("W")})},
                    {.id = "ok", .scope = "s", .defaults = bind({on("Enter", gesture::release)})},
                    }
    };
    harness test(declarations);
    test.press("W");
    test.press("Enter");
    test.frame({"s"});
    check(test.active("walk") && test.input.wz_armed(test.action("ok")) && test.fired("ok") == 0, "a held button looks pressed before it fires");
    test.lose_focus();
    test.release("Enter");
    test.release("W");
    test.frame({"s"});
    check(!test.active("walk") && test.ended("walk") == 1 && !test.input.wz_armed(test.action("ok")) && test.fired("ok") == 0, "focus loss ends everything without a click");
    test.press("Enter");
    test.release("Enter");
    test.frame({"s"});
    check(test.fired("ok") == 1, "a release binding clicks");
}

auto test_axis() -> void {
    const schema declarations{
        .scopes  = {{"s"}},
        .actions = {
                    {.id = "ramp", .scope = "s", .kind = action_kind::axis, .defaults = {.terms = {{1, {on("W")}}}, .axis = {.rise = 2, .linger = 0.2f}}},
                    {.id = "curve", .scope = "s", .kind = action_kind::axis, .defaults = {.terms = {{0.5f, {on("E")}}}, .axis = {.exponent = 2, .wz_inverted = true}}},
                    {.id = "throttle", .scope = "s", .kind = action_kind::axis, .defaults = {.terms = {{1, {force(continuous_role::toggle, "T")}}, {-1, {on("B")}}}}},
                    }
    };
    harness test(declarations);
    check(errors(test.input.keymap()) == 0, "axis declarations are valid");
    const auto near = [](float a, float b) { return std::abs(a - b) < 1e-3f; };
    test.press("W", 0);
    test.frame({"s"}, 0.1);
    test.frame({"s"}, 0.1);
    check(near(test.value("ramp").value, 0.4f), "rises at 2 per second");
    test.release("W", 0);
    test.frame({"s"}, 0.1);
    check(near(test.value("ramp").value, 0.4f), "lingers after release");
    test.frame({"s"}, 0.15);
    check(test.value("ramp").value == 0, "then falls instantly");
    test.press("E");
    test.frame({"s"});
    check(near(test.value("curve").value, -0.25f), "half input squared and inverted");
    test.press("T");
    test.release("T");
    test.frame({"s"});
    check(test.value("throttle").value == 1, "a toggled term latches");
    test.press("B");
    test.frame({"s"});
    check(test.value("throttle").value == 0, "terms add up");
    test.release("B");
    test.press("T");
    test.frame({"s"});
    check(test.value("throttle").value == 0, "toggled off");
}

auto test_motion() -> void {
    const schema declarations{
        .scopes  = {{.id = "walker"},                                                                                                              {.id = "walker.look", .parent = "walker"}},
        .actions = {
                    {.id = "look", .scope = "walker", .kind = action_kind::continuous, .defaults = bind({on("RMB")}), .activates = "walker.look"},
                    {.id = "yaw", .scope = "walker.look", .kind = action_kind::axis, .defaults = {.motions = {{motion::mouse_x, 0.5f}}}},
                    {.id = "turn", .scope = "walker", .kind = action_kind::axis, .defaults = {.motions = {{motion::mouse_x, 1}}}},
                    }
    };
    harness test(declarations);
    test.move(motion::mouse_x, 10);
    test.frame({"walker"});
    check(test.value("turn").delta == 10 && test.value("yaw").delta == 0, "motion goes to the walker without the look layer");
    test.press("RMB");
    test.move(motion::mouse_x, 10);
    test.frame({"walker"});
    check(test.value("yaw").delta == 5 && test.value("turn").delta == 0, "holding the right button routes motion to look");
}

auto test_wheel_and_repeat() -> void {
    const schema declarations{
        .scopes  = {{"s"}                                                             },
        .actions = {
                    {.id = "zoom", .scope = "s", .defaults = bind({on("Ctrl+WhlUp")})},
                    {.id = "down", .scope = "s", .defaults = bind({on("Down", gesture::repeat)})},
                    }
    };
    harness test(declarations);
    test.press("LCtrl");
    test.press("WhlUp");
    test.press("WhlUp");
    test.frame({"s"});
    check(test.fired("zoom") == 2, "each wheel step fires");
    test.release("LCtrl");
    test.press("Down");
    test.frame({"s"}, 0.43);
    check(test.fired("down") == 2, "repeat fires on press and after the delay");
}
}

auto test_scope_instances() -> void {
    const schema declarations{
        .scopes  = {{"inventory"},                                                 {.id = "item", .parent = "inventory"}},
        .actions = {
                    {.id = "equip", .scope = "item", .defaults = bind({on("F")})},
                    {.id = "dismantle", .scope = "item", .defaults = bind({on("X", gesture::hold)})},
                    {.id = "inspect", .scope = "item", .kind = action_kind::continuous, .defaults = bind({on("I")})},
                    }
    };
    harness    test(declarations);
    const auto hovering = [&](uint64_t item) { return std::vector{test.request("item", item)}; };
    test.press("F");
    test.frame(hovering(1));
    check(test.changed("equip", resolver::change_kind::fired) == 1u, "a fired action carries the hovered item");
    test.release("F");
    test.press("X");
    test.frame(hovering(1), 0.1);
    test.frame(hovering(2), 0.1);
    test.frame(hovering(2), 0.3);
    check(test.fired("dismantle") == 0, "moving to another item cancels a hold");
    test.release("X");
    test.press("I");
    test.frame(hovering(1));
    check(test.changed("inspect", resolver::change_kind::started) == 1u, "inspect starts on item 1");
    test.frame(hovering(2));
    check(test.changed("inspect", resolver::change_kind::ended) == 1u && !test.active("inspect"), "moving away ends it on item 1 and starts nothing");
    test.frame(hovering(2));
    check(!test.active("inspect"), "still not matched again");
    test.frame({test.request("inventory", 7)});
    test.release("I");
    test.press("F");
    test.frame(hovering(3));
    check(test.fired("equip") == 1, "a new inventory instance is entered normally");
}

auto test_pointer_reach() -> void {
    const schema declarations{
        .scopes  = {{.id = "app", .wz_hover_one_child = true}, {.id = "ui", .parent = "app"}, {.id = "view", .parent = "app"}},
        .actions = {
                    {.id = "press", .scope = "ui", .kind = action_kind::continuous, .defaults = bind({on("LMB")})},
                    {.id = "scroll", .scope = "ui", .kind = action_kind::axis, .defaults = {.motions = {{motion::wheel_y, 1}}}},
                    {.id = "fire", .scope = "view", .defaults = bind({on("LMB")})},
                    {.id = "zoom", .scope = "view", .kind = action_kind::axis, .defaults = {.motions = {{motion::wheel_y, 1}}}},
                    {.id = "walk", .scope = "view", .defaults = bind({on("W")})},
                    {.id = "look", .scope = "view", .kind = action_kind::continuous, .defaults = bind({on("RMB")})},
                    {.id = "push_to_talk", .scope = "app", .kind = action_kind::continuous, .defaults = bind({on("M4")})},
                    }
    };
    const auto compiled = compile(declarations, {});
    check(errors(compiled) == 0, "the UI and the view may share mouse buttons and wheel motion");
    auto clash = declarations;
    clash.actions.push_back({.id = "menu", .scope = "ui", .defaults = bind({on("W")})});
    check(count(compile(clash, {}), issue_kind::conflict) == 1, "keys reach both and still conflict");

    harness    test(declarations);
    const auto over_ui   = std::vector{test.request("ui"), test.request("view", 0, false)};
    const auto over_view = std::vector{test.request("view")};
    test.press("LMB");
    test.press("W");
    test.press("M4");
    test.move(motion::wheel_y, 1);
    test.frame(over_ui);
    check(test.started("press") == 1 && test.fired("fire") == 0, "a click over the UI presses it");
    check(test.fired("walk") == 1, "keys reach the view under the UI");
    check(test.started("push_to_talk") == 1, "the root scope reaches the pointer everywhere");
    check(test.value("scroll").delta == 1 && test.value("zoom").delta == 0, "the wheel scrolls the UI");
    test.release("LMB");
    test.frame(over_view);
    test.press("LMB");
    test.move(motion::wheel_y, 1);
    test.frame(over_view);
    check(test.fired("fire") == 1 && test.value("zoom").delta == 1, "over the view the click fires and the wheel zooms");
    test.release("LMB");

    test.press("RMB");
    test.frame(over_view);
    check(test.active("look") && test.active("push_to_talk"), "looking while talking");
    test.move(motion::wheel_y, 1);
    test.frame(over_ui);
    check(test.active("look"), "a held mouse button keeps its binding off the view");
    check(test.value("scroll").delta == 1 && test.value("zoom").delta == 0, "the hover chain still follows the pointer");
    test.frame({test.request("ui")});
    check(test.active("look"), "even when the view is not requested at all");
    test.release("RMB");
    test.frame(over_ui);
    check(test.ended("look") == 1, "release ends it");

    test.press("LMB");
    test.frame({test.request("ui", 1)});
    test.frame({test.request("ui", 2)});
    test.release("LMB");
    test.frame({test.request("ui", 2)});
    check(test.changed("press", resolver::change_kind::ended) == 1u, "a drag ends on the element it started on");
}

auto test_text_capture() -> void {
    const schema declarations{
        .scopes  = {{"s"}},
        .actions = {
                    {.id = "walk", .scope = "s", .defaults = bind({on("W")})},
                    {.id = "save", .scope = "s", .defaults = bind({on("Ctrl+S")})},
                    {.id = "close", .scope = "s", .defaults = bind({on("Esc")})},
                    }
    };
    harness test(declarations);
    test.input.set_text_capture(true);
    test.press("W");
    test.press("LCtrl");
    test.press("S");
    test.press("Esc");
    test.frame({"s"});
    check(test.fired("walk") == 0, "typing keys go to the text field");
    check(test.fired("save") == 1 && test.fired("close") == 1, "chords with Ctrl and other keys still reach bindings");
    test.input.set_text_capture(false);
    test.release("W");
    test.press("W");
    test.frame({"s"});
    check(test.fired("walk") == 1, "after the capture the key works again");
}

auto test_entry_text() -> void {
    for (const auto text : {"W", "hold R", "start tap Ctrl+T", "toggle M4", "=general.up", "release =ui.press"}) {
        const auto entry = entry_parse(text);
        check(entry && entry_text(*entry) == text, fmt::format("entry text round trip: {}", text));
    }
    check(!entry_parse("sometimes W") && !entry_parse("hold") && !entry_parse("tap"), "bad entries are rejected");
}

auto test_keymap_file() -> void {
    keymap settings{.hold_seconds = 0.25f};
    settings.overrides["general.up"] = bind({on("Up"), force(continuous_role::start, "Ctrl+T", gesture::tap)});
    settings.overrides["walk.x"]     = {
        .terms   = {{1, {ref("general.right")}}, {-1, {on("Left")}}},
        .motions = {{motion::mouse_x, 0.5f}},
        .axis    = {.dead_zone = 0.1f, .wz_inverted = true}
    };
    std::vector<std::string> problems;
    const auto               loaded = keymap_from_json(keymap_to_json(settings), problems);
    check(problems.empty() && loaded.hold_seconds == 0.25f && loaded.overrides.size() == 2, "the keymap file round trips");
    check(keymap_to_json(loaded) == keymap_to_json(settings), "and writes the same text again");
    const auto& walk = loaded.overrides.at("walk.x");
    check(walk.terms.size() == 2 && walk.motions.size() == 1 && walk.axis.wz_inverted && walk.axis.dead_zone == 0.1f, "axes keep their terms, motion and shape");
    const auto broken = keymap_from_json(R"({"bindings":[{"action":"a","entries":["W","sometimes Q"]}]})", problems);
    check(problems.size() == 1 && broken.overrides.at("a").entries.size() == 1, "an unreadable binding is reported and skipped");
}

auto test_game_keymap() -> void {
    const auto compiled = compile(game_schema(), {});
    for (const auto& item : compiled.issues)
        if (item.wz_error())
            fmt::print("  {}\n", item.text);
    check(errors(compiled) == 0, "the game keymap has no conflicts");

    keymap settings;
    settings.overrides["general.up"] = bind({on("Up")});
    harness test(game_schema(), settings);
    for (const auto [mode, axis] : {
             std::pair{"camera.free", "camera.move_z"},
             {"mode.walker", "walker.move_z"}
    }) {
        test.press("Up");
        test.frame({test.request(mode, 0, false)});
        check(test.value(axis).value == 1, fmt::format("rebinding general.up drives {}", axis));
        test.release("Up");
        test.frame({test.request(mode, 0, false)});
    }
    test.press("W");
    test.frame({test.request("mode.walker", 0, false)});
    check(test.value("walker.move_z").value == 0, "the old key no longer walks");
    test.release("W");
    test.press("Up");
    test.frame({test.request("mode.walker", 0, false), test.request("mode.seat", 0, false)});
    check(test.value("seat.axis_2").value == 1 && test.value("walker.move_z").value == 0, "seated, the walking keys feed the seat instead");
    test.release("Up");
    test.frame({test.request("mode.walker", 0, false)});

    test.press("LMB");
    test.frame({test.request("hud"), test.request("mode.spectator", 0, false)});
    check(test.started("ui.press") == 1 && test.fired("terrain.extract") == 0, "a click on the HUD does not dig");
    test.release("LMB");
    test.frame({test.request("mode.spectator"), test.request("hud", 0, false)});
    test.press("LMB");
    test.frame({test.request("mode.spectator"), test.request("hud", 0, false)});
    check(test.fired("terrain.extract") == 1 && test.started("ui.press") == 0, "a click on the view digs");
    test.release("LMB");
    test.frame({test.request("mode.spectator")});

    test.press("Up");
    test.frame({test.request("diagnostics"), test.request("camera.free", 0, false)});
    check(test.value("camera.move_z").value == 1, "the hovered profiler leaves the game running");
    test.release("Up");
    test.frame({test.request("explorer"), test.request("camera.free", 0, false)});
    test.press("Up");
    test.frame({test.request("explorer"), test.request("camera.free", 0, false)});
    check(test.value("camera.move_z").value == 1, "the open explorer leaves the game running");
    test.release("Up");

    test.press("Q");
    test.frame({test.request("diagnostics"), test.request("mode.build", 0, false)});
    check(test.fired("diagnostics.queue") == 1 && test.value("build.spin_z").value == 0, "the hovered profiler wins a shared key");
    test.release("Q");
    test.frame({test.request("mode.build"), test.request("diagnostics", 0, false)});
    check(!test.input.wz_scope_active(test.input.keymap().find_scope("diagnostics")), "a hover-only scope ignores key-only requests");
    test.press("Q");
    test.frame({test.request("mode.build"), test.request("diagnostics", 0, false)});
    check(test.fired("diagnostics.queue") == 0 && test.value("build.spin_z").value != 0, "away from the profiler the game gets the key");
    test.release("Q");

    test.move(motion::wheel_y, 1);
    test.frame({test.request("mode.walker"), test.request("mode.seat"), test.request("view.orbit")});
    check(test.value("camera.zoom").delta != 0 && test.value("walker.interaction_pick").delta == 0 && test.value("camera.speed").delta == 0, "the wheel zooms the orbit at a helm");
    test.move(motion::wheel_y, 1);
    test.frame({test.request("camera.free"), test.request("mode.build")});
    check(test.value("camera.zoom").delta == 0 && test.value("camera.speed").delta != 0, "a detached camera takes the wheel for its speed");
    test.press("LMB");
    test.frame({test.request("camera.free"), test.request("mode.build")});
    check(test.fired("build.weld") == 1, "build tools keep the pointer while the camera is detached");
    test.release("LMB");
    test.frame({test.request("mode.build")});

    // Instances 1 and 2 are windows; the window scope is requested once per window, hovered first.
    test.press("Esc");
    test.frame({test.request("window", 1), test.request("diagnostics"), test.request("window", 2, false), test.request("mode.spectator", 0, false)});
    check(test.fired("window.close") == 1 && test.changed("window.close", resolver::change_kind::fired) == 1, "Esc closes the hovered window first");
    test.release("Esc");
    test.press("Esc");
    test.frame({test.request("mode.spectator"), test.request("window", 2, false)});
    check(test.changed("window.close", resolver::change_kind::fired) == 2, "Esc then closes the window opened last");
    test.release("Esc");

    test.press("Esc");
    test.frame({test.request("window", 3, false), test.request("window", 1), test.request("settings", 0, false), test.request("mode.spectator", 0, false)});
    check(test.changed("window.close", resolver::change_kind::fired) == 3, "Esc closes the open settings first");
    test.release("Esc");
    test.press("Up");
    test.frame({test.request("settings"), test.request("camera.free", 0, false)});
    check(test.value("camera.move_z").value == 0, "the open settings hold the game still");
    test.release("Up");
}

auto main() -> int {
    test_chord_text();
    test_maximal_match();
    test_modifier_chord_across_scopes();
    test_references();
    test_stateful_reload();
    test_conflicts();
    test_continuous();
    test_focus_loss();
    test_axis();
    test_motion();
    test_wheel_and_repeat();
    test_scope_instances();
    test_pointer_reach();
    test_text_capture();
    test_entry_text();
    test_keymap_file();
    test_game_keymap();
    fmt::print("{}\n", failures ? fmt::format("{} checks failed", failures) : "All input checks passed");
    return failures ? 1 : 0;
}
