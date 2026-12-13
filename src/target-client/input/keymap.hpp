#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

// Declarations, bindings and their compiled form. See docs/input.md.
namespace input {
enum class source_kind : uint8_t { either,
                                   key,
                                   mouse_button,
                                   wheel };

// Keys and mouse buttons use GLFW codes. An either source matches the left or right key.
struct source {
    enum wheel_code : int16_t { wheel_up,
                                wheel_down,
                                wheel_left,
                                wheel_right };
    enum either_code : int16_t { ctrl,
                                 shift,
                                 alt,
                                 super };

    source_kind kind{};
    int16_t     code{};

    auto operator<=>(const source&) const = default;
};

enum class motion : uint8_t { mouse_x,
                              mouse_y,
                              wheel_x,
                              wheel_y };

struct chord {
    std::vector<source> modifiers; // Sorted and unique.
    source              terminal;

    auto operator<=>(const chord&) const = default;
};

enum class gesture : uint8_t { press,
                               release,
                               tap,
                               hold,
                               repeat };
enum class action_kind : uint8_t { once,
                                   continuous,
                                   axis };
// A held binding keeps a continuous state on from press to release; the others set it by gesture.
enum class continuous_role : uint8_t { held,
                                       start,
                                       end,
                                       toggle };

struct binding {
    struct entry {
        std::variant<chord, std::string> trigger; // A chord, or the ID of the action whose chords it takes.
        continuous_role                  role{};
        gesture                          when{};  // Held entries take no gesture.

        auto operator==(const entry&) const -> bool = default;
    };
    // One continuous state of an axis, contributing its scale while on.
    struct term {
        float              scale{1};
        std::vector<entry> entries;

        auto operator==(const term&) const -> bool = default;
    };
    struct entry_motion {
        motion source{};
        float  scale{1};

        auto operator==(const entry_motion&) const -> bool = default;
    };
    struct shape {
        float dead_zone{}, rise{}, fall{}, linger{}, exponent{1}, sensitivity{1};
        bool  wz_inverted{};

        auto operator==(const shape&) const -> bool = default;
    };

    std::vector<entry>        entries; // Once and continuous actions.
    std::vector<term>         terms;   // Axes.
    std::vector<entry_motion> motions; // Axes.
    shape                     axis;

    auto operator==(const binding&) const -> bool = default;
};

struct scope_declaration {
    std::string              id, parent, exclusive_group;
    std::vector<std::string> blocks;
    std::string              label;                // Shown in settings.
    bool                     wz_hover_only{};      // Active only under the pointer; it then wins shared keys.
    bool                     wz_hover_one_child{}; // The pointer is over at most one child subtree at a time.
};

struct action_declaration {
    std::string id, scope; // An empty scope makes the action abstract: only referenced.
    action_kind kind{};
    std::string label;
    binding     defaults;
    int         hint{};    // Hint priority, higher first; 0 hides the action from hints.
    std::string activates; // Continuous only: the scope active while this action is.
};

struct schema {
    std::vector<scope_declaration>  scopes;
    std::vector<action_declaration> actions;
};

struct keymap {
    std::map<std::string, binding, std::less<>> overrides;
    float                                       hold_seconds{0.3f}, repeat_delay{0.4f}, repeat_interval{0.06f};

    auto operator==(const keymap&) const -> bool = default;
};

enum class issue_kind : uint8_t { conflict,
                                  shadow,
                                  unknown_scope,
                                  unknown_reference,
                                  reference_cycle,
                                  invalid_binding };

struct issue {
    issue_kind               kind{};
    std::vector<std::string> actions;
    std::string              text;

    auto wz_error() const -> bool { return kind != issue_kind::shadow; }
};

struct keymap_compiled {
    struct scope {
        std::string      id;
        int              parent{-1}, depth{}, exclusive_group{-1};
        std::vector<int> blocks;
        bool             wz_hover_only{}, wz_hover_one_child{};
    };
    struct action {
        std::string    id, label;
        action_kind    kind{};
        int            scope{-1}, activates{-1}, hint{};
        binding::shape axis;
    };
    // One per continuous action and one per axis term.
    struct state {
        int   action{};
        float scale{1};
    };
    struct entry {
        int             action{}, state{-1};
        chord           keys;
        continuous_role role{};
        gesture         when{};

        auto wz_held() const -> bool { return state >= 0 && role == continuous_role::held; }
    };
    struct entry_motion {
        int    action{};
        motion source{};
        float  scale{1};
    };

    std::vector<scope>        scopes;
    std::vector<action>       actions;
    std::vector<state>        states;
    std::vector<entry>        entries;
    std::vector<entry_motion> motions;
    std::vector<issue>        issues;
    float                     hold_seconds{}, repeat_delay{}, repeat_interval{};

    auto find_scope(std::string_view id) const -> int;
    auto find_action(std::string_view id) const -> int;
    auto wz_ancestor(int ancestor, int scope) const -> bool; // True for the scope itself.
    auto wz_coactive(int a, int b) const -> bool;
    // Mouse buttons, wheel steps and motion reach only the hover chain and activated scopes. The
    // hover chain may branch, except below a scope whose children are hovered one at a time.
    auto wz_pointer_coactive(int a, int b) const -> bool;
    auto wz_activated(int scope) const -> bool;  // The scope or an ancestor is activated by an action.
    auto wz_hover_only(int scope) const -> bool; // The scope or an ancestor.
    // The entries of an action, references resolved.
    auto chords(int action) const -> std::vector<const entry*>;
};

auto compile(const schema& declarations, const keymap& settings) -> keymap_compiled;

auto                                                   source_name(source value) -> std::string;
auto                                                   chord_text(const chord& value) -> std::string;
auto                                                   chord_parse(std::string_view text) -> std::optional<chord>;
auto                                                   wz_pointer(source value) -> bool;
// GLFW codes of the left and right key behind each either source.
inline constexpr std::array<std::array<int16_t, 2>, 4> k_either_keys{
    {{341, 345}, {340, 344}, {342, 346}, {343, 347}}
};
// The either source of a left or right Ctrl, Shift, Alt or Super key.
auto either_of(source value) -> std::optional<source>;
// Key text of an action's bindings, references resolved, such as "W/Up" or "Hold R".
auto keys_text(const keymap_compiled& keymap, int action) -> std::string;

// Entry text as stored in settings: optional role and gesture words, then a chord or =action.
// Examples: "W", "hold R", "start tap Ctrl+T", "=general.up".
auto entry_text(const binding::entry& value) -> std::string;
auto entry_parse(std::string_view text) -> std::optional<binding::entry>;
auto motion_name(motion value) -> std::string_view;
auto motion_parse(std::string_view text) -> std::optional<motion>;
}
