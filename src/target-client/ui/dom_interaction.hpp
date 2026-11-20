#pragma once

#include "input/input_state.hpp"
#include "input/ui_action_map.hpp"
#include "ui/dom_hit_test.hpp"
#include "ui/dom_node.hpp"


// Delivered to the active capture scope (if any) once per update() call — before, and regardless
// of, whatever normal hit-tested dispatch (click bubbling, keyboard, focus navigation) does with
// the same underlying input this frame. This is the general mechanism something like a
// dropdown/popover menu needs for "a click or drag anywhere outside me closes me": that condition
// can't be expressed as a handler on any one tree node, since "everywhere else" isn't a node —
// only a scope that hears about every event, everywhere, unconditionally, can decide that for
// itself (typically by checking whether `hit` falls inside the menu's own subtree).
struct dom_capture_event {
    handle_dom_node hit; // whatever hit_test found this frame; may be invalid
    glm::vec2       mouse_position{0.0f};
    bool            wz_confirm_down{false};
    bool            wz_confirm_pressed{false};  // this-frame press edge
    bool            wz_confirm_released{false}; // this-frame release edge
};

using dom_capture_listener = std::function<void(const dom_capture_event&)>;

// Tracks hover/press/focus across frames — kept separate from dom_tree itself for the same reason
// input_state is kept separate from raw GLFW callbacks: this persists frame to frame while the
// tree's *layout* (computed_position/computed_size) is rebuilt from scratch every frame (see
// dom_layout::layout_tree's own comment). A node's handle stays meaningful across that rebuild as
// long as the caller doesn't destroy/recreate it (see dom_tree's own comment), which is what lets
// hover/press/focus survive layout churn without the UI code rebuilding the tree every frame.
class dom_interaction_state {
public:
    // A modal inspector consumes input independently of the normal DOM. Disarm any old press or
    // drag so closing it cannot release a previously armed button in the game/menu below it.
    auto reset(dom_tree& tree) -> void {
        if (m_p_last_tree == &tree) {
            if (auto* node = tree.get(m_hovered))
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
        m_p_last_tree        = nullptr;
        m_capture_listener   = nullptr;
    }

    auto update(dom_tree& tree, handle_dom_node root, const input_state& input, const ui_action_map& actions) -> void {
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

        const handle_dom_node hit = hit_test(tree, root, input.mouse_position());

        if (m_capture_listener) {
            m_capture_listener(dom_capture_event{
                .hit                 = hit,
                .mouse_position      = input.mouse_position(),
                .wz_confirm_down     = actions.wz_down(ui_action::confirm, input),
                .wz_confirm_pressed  = actions.wz_pressed(ui_action::confirm, input),
                .wz_confirm_released = actions.wz_released(ui_action::confirm, input),
            });
        }

        update_hover(tree, hit);
        update_hover_events(tree, hit, input);
        update_press_and_click(tree, hit, input, actions);
        update_drag(tree, hit, input, actions);
        update_keyboard(tree, input);
        update_focus_navigation(tree, hit, input, actions);
    }

    // Only one capture scope can be active at a time — setting a new one replaces whatever was
    // there. Typical use: a menu, on opening, installs a listener that closes itself the moment
    // wz_confirm_pressed is true and `hit` isn't inside its own subtree, then clears the scope
    // again once closed.
    auto set_capture_scope(dom_capture_listener listener) -> void {
        m_capture_listener = std::move(listener);
    }

    auto clear_capture_scope() -> void {
        m_capture_listener = nullptr;
    }

private:
    auto rebuild_focus_order(dom_tree& tree, handle_dom_node root) -> void {
        m_v_focus_order.clear();
        collect_focusable(tree, root);

        // A previously-focused node might not exist in this frame's rebuilt tree, or might no
        // longer be focusable — drop focus rather than keep invoking a stale handle's on_click
        // every confirm press.
        if (m_focused.wz_valid() && std::find(m_v_focus_order.begin(), m_v_focus_order.end(), m_focused) == m_v_focus_order.end())
            m_focused = {};
    }

    auto collect_focusable(dom_tree& tree, handle_dom_node handle) -> void {
        const dom_node* p_node = tree.get(handle);
        if (!p_node)
            return;

        if (p_node->style.wz_focusable)
            m_v_focus_order.push_back(handle);
        for (handle_dom_node child : p_node->v_children)
            collect_focusable(tree, child);
    }

    auto update_hover(dom_tree& tree, handle_dom_node hit) -> void {
        if (hit == m_hovered)
            return;
        if (dom_node* p_old = tree.get(m_hovered))
            p_old->wz_hovered = false;
        if (dom_node* p_new = tree.get(hit))
            p_new->wz_hovered = true;
        m_hovered = hit;
    }

    // Resolves hit_test's exact node up to a single "effective hover target" (nearest ancestor
    // with any of the three handlers set), then fires enter/leave only when *that resolved
    // target* changes, not on every raw hit-node change — moving the cursor between two
    // descendants that both bubble to the same ancestor is one continuous hover on that ancestor
    // (an on_hover_move), not a leave-then-immediately-re-enter of it.
    auto update_hover_events(dom_tree& tree, handle_dom_node hit, const input_state& input) -> void {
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

    // Standard button semantics: confirm-pressed over a node arms it; the click only fires if
    // confirm is released while still over that *same* node (dragging off target and releasing
    // elsewhere cancels it, matching how every native button widget behaves). "Over a node" here
    // means the nearest on_click-bearing ancestor of whatever hit_test actually returned, not
    // necessarily the hit node itself — see find_ancestor_with's own comment for why.
    auto update_press_and_click(dom_tree& tree, handle_dom_node hit, const input_state& input, const ui_action_map& actions) -> void {
        if (actions.wz_pressed(ui_action::confirm, input) && hit.wz_valid()) {
            m_pressed = find_ancestor_with(tree, hit, [](const dom_node& node) { return static_cast<bool>(node.on_click); });
            if (dom_node* p_node = tree.get(m_pressed))
                p_node->wz_pressed = true;
        }

        if (actions.wz_released(ui_action::confirm, input)) {
            if (dom_node* p_pressed = tree.get(m_pressed))
                p_pressed->wz_pressed = false;

            const handle_dom_node released_target =
                find_ancestor_with(tree, hit, [](const dom_node& node) { return static_cast<bool>(node.on_click); });
            if (m_pressed.wz_valid() && m_pressed == released_target) {
                if (dom_node* p_node = tree.get(m_pressed))
                    p_node->on_click();
            }
            m_pressed = {};
        }
    }

    // Drag targets whichever node bubbling resolves to *at press time* and keeps dispatching to
    // exactly that node until release, regardless of where the cursor wanders afterward — the
    // opposite of hover's always-follow-the-cursor resolution, and deliberately so: dragging a
    // handle past its own edges shouldn't end the drag. wz_pressed(confirm) is also true on the
    // press frame, so the press branch returns early rather than falling into the move branch too
    // and firing a redundant zero-delta on_drag_move immediately after on_drag_start.
    auto update_drag(dom_tree& tree, handle_dom_node hit, const input_state& input, const ui_action_map& actions) -> void {
        const auto has_drag_handler = [](const dom_node& node) {
            return static_cast<bool>(node.on_drag_start) || static_cast<bool>(node.on_drag_move) ||
                   static_cast<bool>(node.on_drag_end);
        };

        if (actions.wz_pressed(ui_action::confirm, input) && hit.wz_valid()) {
            m_drag_target        = find_ancestor_with(tree, hit, has_drag_handler);
            m_last_drag_position = input.mouse_position();
            if (dom_node* p_node = tree.get(m_drag_target); p_node && p_node->on_drag_start)
                p_node->on_drag_start(m_last_drag_position);
            return;
        }

        if (!m_drag_target.wz_valid())
            return;

        if (actions.wz_down(ui_action::confirm, input)) {
            const glm::vec2 mouse = input.mouse_position();
            if (dom_node* p_node = tree.get(m_drag_target); p_node && p_node->on_drag_move)
                p_node->on_drag_move(mouse, mouse - m_last_drag_position);
            m_last_drag_position = mouse;
        }

        if (actions.wz_released(ui_action::confirm, input)) {
            if (dom_node* p_node = tree.get(m_drag_target); p_node && p_node->on_drag_end)
                p_node->on_drag_end(input.mouse_position());
            m_drag_target = {};
        }
    }

    // Keyboard events target whichever node is currently focused (there's no mouse position
    // involved), then bubble up through ancestors the same way a click does — see
    // find_ancestor_with's own comment. Scans every key code every frame (a few hundred bool
    // checks, negligible) rather than requiring input_state to expose "which keys changed this
    // frame" as its own list.
    auto update_keyboard(dom_tree& tree, const input_state& input) -> void {
        if (!m_focused.wz_valid())
            return;

        for (int key = 0; key < input_state::k_key_code_count; ++key) {
            if (input.wz_key_pressed(key))
                dispatch_key(tree, key, /*wz_down=*/true);
            if (input.wz_key_released(key))
                dispatch_key(tree, key, /*wz_down=*/false);
        }
    }

    auto dispatch_key(dom_tree& tree, int key, bool wz_down) -> void {
        const handle_dom_node target = find_ancestor_with(tree, m_focused, [wz_down](const dom_node& node) {
            return static_cast<bool>(wz_down ? node.on_key_down : node.on_key_up);
        });
        dom_node*             p_node = tree.get(target);
        if (!p_node)
            return;

        if (wz_down)
            p_node->on_key_down(key);
        else
            p_node->on_key_up(key);
    }

    // Tab / Shift+Tab cycles keyboard focus through every wz_focusable node (in tree order);
    // confirm activates the focused node. confirm is bound to both Enter and left-click (see
    // make_default_ui_action_map), so a keyboard-driven confirm is only recognized here when the
    // mouse isn't over anything — otherwise a left-click would double-fire on_click, once through
    // update_press_and_click's mouse-target path and once here through the keyboard-focus path.
    auto update_focus_navigation(dom_tree& tree, handle_dom_node hit, const input_state& input, const ui_action_map& actions) -> void {
        if (!m_v_focus_order.empty() && actions.wz_pressed(ui_action::focus_next, input))
            set_focus(tree, advance_focus(input.wz_shift_down() ? -1 : 1));

        if (!hit.wz_valid() && m_focused.wz_valid() && actions.wz_pressed(ui_action::confirm, input)) {
            if (dom_node* p_node = tree.get(m_focused); p_node && p_node->on_click)
                p_node->on_click();
        }
    }

    auto set_focus(dom_tree& tree, handle_dom_node handle) -> void {
        if (dom_node* p_old = tree.get(m_focused))
            p_old->wz_focused = false;
        if (dom_node* p_new = tree.get(handle))
            p_new->wz_focused = true;
        m_focused = handle;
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

    // Shared bubbling primitive behind both click (update_press_and_click) and keyboard
    // (dispatch_key) dispatch: hit_test/focus name the exact node an event logically originates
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
    dom_capture_listener         m_capture_listener;
};
