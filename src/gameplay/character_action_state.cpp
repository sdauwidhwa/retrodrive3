#include "gameplay/character_action_state.hpp"
#include "gameplay/game_content.hpp"
#include "gameplay/game_data_error.hpp"

namespace {
auto wz_holds(const character_action_state_definition& state, const character_action_context& context) -> bool {
    return std::ranges::all_of(state.conditions, [&](const character_action_condition& condition) {
        if (const auto* p_grounded = std::get_if<action_condition_grounded>(&condition))
            return context.wz_grounded == p_grounded->wz_grounded;
        if (std::holds_alternative<action_condition_on_station>(condition))
            return context.wz_on_station;
        return context.wz_extraction_requested;
    });
}

struct character_action_step {
    const compiled_game_content&                  content;
    std::span<const character_action_state_entry> previous;
    const character_action_context&               context;
    uint64_t                                      tick;
    std::vector<character_action_state_entry>&    next;

    auto wz_active(character_action_state state) const -> bool { return std::ranges::contains(previous, state, &character_action_state_entry::state); }

    auto enter(character_action_state state) -> void {
        const auto found = std::ranges::find(previous, state, &character_action_state_entry::state);
        next.push_back({state, found != previous.end() ? found->tick_entered : tick});
        const auto& states   = content.character_action_states;
        const auto& children = content.character_action_state_children[state.value];
        if (states[state.value].wz_parallel) {
            for (const auto child : children)
                enter(child);
            return;
        }
        std::optional<character_action_state> chosen;
        if (const auto current = std::ranges::find_if(children, [&](character_action_state child) { return wz_active(child); }); current != children.end() && wz_holds(states[current->value], context))
            chosen = *current;
        for (const auto child : children) {
            if (chosen && states[child.value].priority <= states[chosen->value].priority)
                break;
            if (wz_holds(states[child.value], context)) {
                chosen = child;
                break;
            }
        }
        if (chosen)
            enter(*chosen);
    }
};
}

auto character_action_state_children(std::span<const character_action_state_definition> states) -> std::vector<std::vector<character_action_state>> {
    std::vector<std::vector<character_action_state>> children(states.size());
    for (size_t i = 0; i < states.size(); ++i)
        if (states[i].parent)
            children[states[i].parent->index.value].push_back({static_cast<uint16_t>(i)});
    for (auto& list : children)
        std::ranges::stable_sort(list, std::greater{}, [&](character_action_state state) { return states[state.value].priority; });
    return children;
}

auto check_character_action_state_catalog(std::span<const character_action_state_definition> states) -> void {
    for (const auto& state : states) {
        int depth = 0;
        for (auto parent = state.parent; parent; parent = states[parent->index.value].parent)
            if (++depth >= k_character_action_state_depth)
                throw game_data_error(state.id, "parent", fmt::format("is nested deeper than {} levels, or its parents loop", k_character_action_state_depth), fmt::format("character action state {} is nested deeper than {} levels, or its parents loop", state.id, k_character_action_state_depth));
        if (state.parent && states[state.parent->index.value].wz_parallel && !state.conditions.empty())
            throw game_data_error(state.id, "conditions", "is a region of a parallel state, so it takes no conditions", fmt::format("character action state {} is a region of a parallel state, so it takes no conditions", state.id));
    }
}

auto step_character_action_states(std::vector<character_action_state_entry>& active, character_action_state root, const character_action_context& context, uint64_t tick) -> void {
    std::vector<character_action_state_entry> next;
    next.reserve(active.size() + 2);
    character_action_step{.content = game_content(), .previous = active, .context = context, .tick = tick, .next = next}.enter(root);
    active = std::move(next);
}

auto character_action_behaviours(std::span<const character_action_state_entry> active) -> character_action_behaviour_set {
    const auto&                    states = game_content().character_action_states;
    character_action_behaviour_set set{};
    for (const auto& entry : active)
        for (const auto& behaviour : states[entry.state.value].behaviours)
            set |= 1u << behaviour.index();
    return set;
}

auto character_action_state_leaves(std::span<const character_action_state_entry> active) -> std::vector<character_action_state> {
    const auto&                         states = game_content().character_action_states;
    std::vector<character_action_state> leaves;
    for (const auto& entry : active)
        if (std::ranges::none_of(active, [&](const character_action_state_entry& other) { return states[other.state.value].parent && states[other.state.value].parent->index == entry.state; }))
            leaves.push_back(entry.state);
    return leaves;
}
