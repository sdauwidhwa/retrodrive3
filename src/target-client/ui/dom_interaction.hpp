#pragma once

#include "input/controls.hpp"
#include "ui/dom_hit_test.hpp"
#include "ui/dom_node.hpp"


// Something under the pointer belongs to the UI: a visible box, a handler, a scope or an action.
// Otherwise the pointer passes through to whatever lies behind the tree, such as the game view.
inline auto dom_wz_opaque(const dom_tree& tree, handle_dom_node handle) -> bool {
    for (const dom_node* p_node = tree.get(handle); p_node; p_node = tree.get(p_node->parent))
        if (p_node->style.background_color.w > 0 || p_node->on_click || p_node->on_drag_start || p_node->on_hover_enter || p_node->on_wheel || p_node->tooltip || p_node->action >= 0 ||
            p_node->style.wz_focusable || (p_node->scope >= 0 && p_node->parent.wz_valid()))
            return true;
    return false;
}

// The scopes from a node up to the root, innermost first, each with its node as the instance.
inline auto dom_scope_chain(const dom_tree& tree, handle_dom_node handle, bool wz_hover, std::vector<input::scope_request>& out) -> void {
    for (const dom_node* p_node = tree.get(handle); p_node; p_node = tree.get(p_node->parent)) {
        if (p_node->focus_scope >= 0 && p_node->wz_focused && !wz_hover)
            out.push_back({p_node->focus_scope, dom_instance(tree, handle), false});
        if (p_node->scope >= 0)
            out.push_back({p_node->scope, dom_instance(tree, handle), wz_hover});
        handle = p_node->parent;
    }
}

// Tracks hover/press/focus across frames — kept separate from dom_tree itself for the same reason
// input is kept separate from raw GLFW callbacks: this persists frame to frame while the
// tree's *layout* (computed_position/computed_size) is rebuilt from scratch every frame (see
// dom_layout::layout_tree's own comment). A node's handle stays meaningful across that rebuild as
// long as the caller doesn't destroy/recreate it (see dom_tree's own comment), which is what lets
// hover/press/focus survive layout churn without the UI code rebuilding the tree every frame.
class dom_interaction_state {
public:
    auto wz_dragging() const -> bool { return m_drag_target.wz_valid(); }
    // A modal inspector consumes input independently of the normal DOM. Disarm any old press or
    // drag so closing it cannot release a previously armed button in the game/menu below it.
    auto reset(dom_tree& tree) -> void {
        if (m_p_last_tree == &tree) {
            for (auto* node = tree.get(m_hovered); node; node = tree.get(node->parent))
                node->wz_hovered = false;
            if (auto* node = tree.get(m_pressed))
                node->wz_pressed = false;
            if (auto* node = tree.get(m_focused))
                node->wz_focused = false;
        }
        m_v_focus_order.clear();
        m_hovered            = {};
        m_hover_event_target = {};
        m_pressed            = {};
        m_drag_target        = {};
        m_focused            = {};
        m_focused_key        = 0;
        m_p_last_tree        = nullptr;
    }

    auto focused(const dom_tree& tree) const -> handle_dom_node { return m_p_last_tree == &tree ? m_focused : handle_dom_node{}; }
    auto hovered(const dom_tree& tree) const -> handle_dom_node { return m_p_last_tree == &tree ? m_hovered : handle_dom_node{}; }

    auto set_focus(dom_tree& tree, handle_dom_node handle) -> void {
        if (dom_node* p_old = tree.get(m_focused))
            p_old->wz_focused = false;
        dom_node* p_new = tree.get(handle);
        if (p_new)
            p_new->wz_focused = true;
        m_focused     = handle;
        m_focused_key = p_new ? p_new->key : 0;
    }

    auto update(dom_tree& tree, handle_dom_node root, input::controls& input) -> void {
        // Every handle this object remembers (hover/press/focus/drag) is only meaningful for the
        // exact dom_tree instance that minted it — a *different* tree has its own, unrelated
        // index+generation assignment, so a stale handle from the old one could silently alias an
        // unrelated node in the new one instead of failing safely (same risk dom_tree's own class
        // comment already flags: "as long as the caller doesn't destroy/recreate it"). If the
        // tree instance changes out from under this interaction state, drop everything remembered
        // rather than risk that. This doesn't catch the same tree instance being cleared and
        // rebuilt in place (dom_tree has no epoch/generation of its own to detect that) — a rarer,
        // more advanced usage this v1 doesn't defend against yet.
        if (&tree != m_p_last_tree) {
            m_v_focus_order.clear();
            m_hovered            = {};
            m_hover_event_target = {};
            m_pressed            = {};
            m_drag_target        = {};
            m_focused            = {};
            m_p_last_tree        = &tree;
        }

        rebuild_focus_order(tree, root);
        input.set_text_input(std::nullopt);

        const handle_dom_node hit = hit_test(tree, root, input.mouse_position());

        update_hover(tree, hit);
        update_hover_events(tree, hit, input);
        update_press_and_click(tree, hit, input);
        update_drag(tree, hit, input);
        update_wheel(tree, hit, input);
        update_focus_navigation(tree, input);
        update_action_buttons(tree, root, input);
        if (dom_node* p_node = tree.get(m_focused); p_node && p_node->on_focused_input)
            p_node->on_focused_input(input);
    }

private:
    auto rebuild_focus_order(dom_tree& tree, handle_dom_node root) -> void {
        m_v_focus_order.clear();
        collect_focusable(tree, root);

        // A previously-focused node might not exist in this frame's rebuilt tree, or might no
        // longer be focusable — drop focus rather than keep invoking a stale handle's on_click
        // every confirm press.
        if (m_focused.wz_valid() && std::find(m_v_focus_order.begin(), m_v_focus_order.end(), m_focused) == m_v_focus_order.end()) {
            const auto same = m_focused_key ? std::ranges::find_if(m_v_focus_order, [&](handle_dom_node handle) { return tree.get(handle)->key == m_focused_key; }) : m_v_focus_order.end();
            m_focused       = {};
            if (same != m_v_focus_order.end())
                set_focus(tree, *same);
        }
    }

    auto collect_focusable(dom_tree& tree, handle_dom_node handle) -> void {
        const dom_node* p_node = tree.get(handle);
        // What the pointer cannot reach, Tab cannot reach either.
        if (!p_node || p_node->style.wz_pointer_transparent)
            return;

        if (p_node->style.wz_focusable)
            m_v_focus_order.push_back(handle);
        for (handle_dom_node child : p_node->v_children)
            collect_focusable(tree, child);
    }

    // Like CSS :hover, the hit node and its ancestors are hovered.
    auto update_hover(dom_tree& tree, handle_dom_node hit) -> void {
        if (hit == m_hovered)
            return;
        for (dom_node* p_node = tree.get(m_hovered); p_node; p_node = tree.get(p_node->parent))
            p_node->wz_hovered = false;
        for (dom_node* p_node = tree.get(hit); p_node; p_node = tree.get(p_node->parent))
            p_node->wz_hovered = true;
        m_hovered = hit;
    }

    // Resolves hit_test's exact node up to a single "effective hover target" (nearest ancestor
    // with any of the three handlers set), then fires enter/leave only when *that resolved
    // target* changes, not on every raw hit-node change — moving the cursor between two
    // descendants that both bubble to the same ancestor is one continuous hover on that ancestor
    // (an on_hover_move), not a leave-then-immediately-re-enter of it.
    auto update_hover_events(dom_tree& tree, handle_dom_node hit, const input::controls& input) -> void {
        const auto has_hover_handler = [](const dom_node& node) {
            return static_cast<bool>(node.on_hover_enter) || static_cast<bool>(node.on_hover_move) ||
                   static_cast<bool>(node.on_hover_leave);
        };
        const handle_dom_node resolved = find_ancestor_with(tree, hit, has_hover_handler);
        const glm::vec2       mouse    = input.mouse_position();

        if (resolved != m_hover_event_target) {
            if (dom_node* p_old = tree.get(m_hover_event_target); p_old && p_old->on_hover_leave)
                p_old->on_hover_leave(mouse);
            if (dom_node* p_new = tree.get(resolved); p_new && p_new->on_hover_enter)
                p_new->on_hover_enter(mouse);
            m_hover_event_target = resolved;
        } else if (dom_node* p_node = tree.get(resolved); p_node && p_node->on_hover_move) {
            p_node->on_hover_move(mouse);
        }
    }

    // Standard button semantics: a press over a node arms it; the click only fires if the press is
    // released while still over that same node. "Over a node" means the nearest clickable ancestor
    // of whatever hit_test returned. A press also moves focus to the nearest focusable ancestor, or
    // clears it when there is none, as clicking beside a text field ends typing in it.
    auto update_press_and_click(dom_tree& tree, handle_dom_node hit, input::controls& input) -> void {
        const auto clickable = [](const dom_node& node) { return static_cast<bool>(node.on_click) || node.action >= 0; };
        if (input.started(input::act::ui_press) && hit.wz_valid()) {
            for (auto node = hit; const dom_node* p_node = tree.get(node); node = p_node->parent)
                if (p_node->on_press_within)
                    p_node->on_press_within();
            m_pressed = find_ancestor_with(tree, hit, clickable);
            set_focus(tree, find_ancestor_with(tree, hit, [](const dom_node& node) { return node.style.wz_focusable; }));
        }
        if (input.ended(input::act::ui_press)) {
            const handle_dom_node released_target = find_ancestor_with(tree, hit, clickable);
            if (m_pressed.wz_valid() && m_pressed == released_target)
                activate(tree, m_pressed, input);
            m_pressed = {};
        }
    }

    // Runs a node's click handler, or triggers the action it names.
    static auto activate(dom_tree& tree, handle_dom_node handle, input::controls& input) -> void {
        dom_node* p_node = tree.get(handle);
        if (!p_node)
            return;
        if (p_node->on_click)
            p_node->on_click();
        else if (p_node->action >= 0)
            input.trigger(p_node->action);
    }

    // Drag targets whichever node bubbling resolves to at press time and keeps dispatching to that
    // node until release, wherever the cursor goes: dragging a handle past its own edges does not
    // end the drag.
    auto update_drag(dom_tree& tree, handle_dom_node hit, const input::controls& input) -> void {
        const auto has_drag_handler = [](const dom_node& node) {
            return static_cast<bool>(node.on_drag_start) || static_cast<bool>(node.on_drag_move) ||
                   static_cast<bool>(node.on_drag_end);
        };

        if (input.started(input::act::ui_press) && hit.wz_valid()) {
            m_drag_target        = find_ancestor_with(tree, hit, has_drag_handler);
            m_last_drag_position = input.mouse_position();
            if (dom_node* p_node = tree.get(m_drag_target); p_node && p_node->on_drag_start)
                p_node->on_drag_start(m_last_drag_position);
            return;
        }

        if (!m_drag_target.wz_valid())
            return;

        if (input.active(input::act::ui_press)) {
            const glm::vec2 mouse = input.mouse_position();
            if (dom_node* p_node = tree.get(m_drag_target); p_node && p_node->on_drag_move)
                p_node->on_drag_move(mouse, mouse - m_last_drag_position);
            m_last_drag_position = mouse;
        }

        if (input.ended(input::act::ui_press)) {
            if (dom_node* p_node = tree.get(m_drag_target); p_node && p_node->on_drag_end)
                p_node->on_drag_end(input.mouse_position());
            m_drag_target = {};
        }
    }

    auto update_wheel(dom_tree& tree, handle_dom_node hit, const input::controls& input) -> void {
        const float notches = input.axis(input::act::ui_scroll).delta;
        if (notches == 0.0f)
            return;
        const auto target = find_ancestor_with(tree, hit, [](const dom_node& node) { return static_cast<bool>(node.on_wheel); });
        if (dom_node* p_node = tree.get(target))
            p_node->on_wheel(notches);
    }

    // Focus moves through every wz_focusable node in tree order; confirm activates the focused node
    // wherever the pointer rests.
    auto update_focus_navigation(dom_tree& tree, input::controls& input) -> void {
        if (!m_v_focus_order.empty() && input.fired(input::act::ui_focus_next))
            set_focus(tree, advance_focus(1));
        if (!m_v_focus_order.empty() && input.fired(input::act::ui_focus_previous))
            set_focus(tree, advance_focus(-1));
        if (m_focused.wz_valid() && input.fired(input::act::ui_confirm))
            activate(tree, m_focused, input);
    }

    // A button naming an action looks pressed while one of the action's bindings is held.
    auto update_action_buttons(dom_tree& tree, handle_dom_node handle, const input::controls& input) -> void {
        dom_node* p_node = tree.get(handle);
        if (!p_node)
            return;
        p_node->wz_pressed = handle == m_pressed || (p_node->action >= 0 && input.armed(p_node->action));
        for (const auto child : p_node->v_children)
            update_action_buttons(tree, child, input);
    }

    auto advance_focus(int direction) const -> handle_dom_node {
        const auto it = std::find(m_v_focus_order.begin(), m_v_focus_order.end(), m_focused);
        if (it == m_v_focus_order.end())
            return direction > 0 ? m_v_focus_order.front() : m_v_focus_order.back();

        const auto index = std::distance(m_v_focus_order.begin(), it);
        const auto count = static_cast<std::ptrdiff_t>(m_v_focus_order.size());
        const auto next  = ((index + direction) % count + count) % count;
        return m_v_focus_order[static_cast<std::size_t>(next)];
    }

    // Shared bubbling primitive behind click, drag and hover dispatch: hit_test names the exact
    // node an event logically originates
    // from, but that node (e.g. a text label nested inside a clickable panel) doesn't necessarily
    // own the handler for it — the nearest ancestor that does is the one meant to receive it,
    // same as a real DOM event bubbling up from its target until something handles it.
    template <typename THasHandler>
    static auto find_ancestor_with(dom_tree& tree, handle_dom_node handle, THasHandler&& has_handler) -> handle_dom_node {
        for (handle_dom_node current = handle; current.wz_valid();) {
            dom_node* p_node = tree.get(current);
            if (!p_node)
                return {};
            if (has_handler(*p_node))
                return current;
            current = p_node->parent;
        }
        return {};
    }

    const dom_tree*              m_p_last_tree{nullptr};
    std::vector<handle_dom_node> m_v_focus_order;
    handle_dom_node              m_hovered;
    handle_dom_node              m_hover_event_target;
    handle_dom_node              m_pressed;
    handle_dom_node              m_drag_target;
    glm::vec2                    m_last_drag_position{0.0f};
    handle_dom_node              m_focused;
    std::uint64_t                m_focused_key{};
};
