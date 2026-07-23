#pragma once

#include "engine/core/handle_pool.hpp"
#include "engine/graphics/render_scene.hpp"

#include <algorithm>
#include <vector>

#include <glm/ext/matrix_float4x4.hpp>

struct tag_game_object {};
using handle_game_object = compact_handle<tag_game_object>;

struct game_object {
    transform                       local_transform;
    glm::mat4                       world_transform{1.0f};
    handle_game_object              parent;
    std::vector<handle_game_object> children;
    handle_rendered_object_primary  render_primary;
    handle_rendered_object_simple   render_simple;
};

struct destroyed_render_handles {
    std::vector<handle_rendered_object_primary> v_primary;
    std::vector<handle_rendered_object_simple>  v_simple;
};

// Parent/child transform tree. Objects are referenced by handle_game_object (index +
// generation), never by pointer, so a future networking layer can name "which object" without
// touching memory addresses — the same compact_handle/compact_pool idiom already used throughout
// engine/graphics for meshes, materials, and render objects.
class game_object_registry {
public:
    auto create(transform local = {}, handle_game_object parent = {}) -> handle_game_object {
        game_object object;
        object.local_transform = local;
        const handle_game_object handle = m_objects.create(std::move(object));

        if (game_object* p_parent = m_objects.get(parent)) {
            p_parent->children.push_back(handle);
            m_objects.get(handle)->parent = parent;
        } else {
            m_roots.push_back(handle);
        }
        return handle;
    }

    // Destroys handle and its whole subtree, returning any render handles they carried so the
    // caller can clean those up in render_scene (this class never touches render_scene itself
    // except in sync_render_transforms, keeping the dependency one-directional).
    auto destroy(handle_game_object handle) noexcept -> destroyed_render_handles {
        destroyed_render_handles orphaned;
        if (!m_objects.wz_alive(handle))
            return orphaned;

        // compact_pool::destroy() is swap-remove: it can relocate an unrelated live
        // element, so a game_object* obtained before another destroy() call in this pool is not
        // safe to use afterward. Collect the whole subtree read-only first, mutate only after.
        std::vector<handle_game_object> subtree;
        collect_subtree(handle, subtree, orphaned);

        const handle_game_object parent = m_objects.get(handle)->parent;
        unlink(handle, parent);

        for (handle_game_object member : subtree)
            m_objects.destroy(member);

        return orphaned;
    }

    // Re-parents child under new_parent (or to root, if new_parent is invalid — this is how
    // "unparent" is expressed; there's no separate method for it). Silently no-ops on a dead
    // child/new_parent or a reparent that would create a cycle, matching compact_pool's existing
    // convention of silently no-op'ing on a dead handle rather than throwing.
    auto set_parent(handle_game_object child, handle_game_object new_parent) noexcept -> void {
        if (!m_objects.wz_alive(child))
            return;
        if (new_parent.wz_valid() && !m_objects.wz_alive(new_parent))
            return;
        if (new_parent.wz_valid() && (new_parent == child || wz_ancestor(child, new_parent)))
            return;

        const handle_game_object old_parent = m_objects.get(child)->parent;
        unlink(child, old_parent);

        if (game_object* p_new_parent = m_objects.get(new_parent)) {
            p_new_parent->children.push_back(child);
            m_objects.get(child)->parent = new_parent;
        } else {
            m_objects.get(child)->parent = {};
            m_roots.push_back(child);
        }
    }

    auto get(handle_game_object handle) noexcept -> game_object* {
        return m_objects.get(handle);
    }

    auto get(handle_game_object handle) const noexcept -> const game_object* {
        return m_objects.get(handle);
    }

    // Pre-order DFS from the roots: every parent's world_transform is finalized before its
    // children are visited. Always recomputes every object rather than dirty-flagging — expected
    // counts (ship parts) are tens to hundreds, not millions, so this isn't worth the complexity
    // yet. No dependency on rendering types; see sync_render_transforms for that half.
    auto tick() noexcept -> void {
        for (handle_game_object root : m_roots)
            tick_recursive(root, glm::mat4{1.0f});
    }

    // Separate from tick() specifically so transform propagation has no render_scene dependency.
    auto sync_render_transforms(render_scene& scene) const noexcept -> void {
        for (const game_object& object : m_objects.items()) {
            if (rendered_object_primary* p_render = scene.get(object.render_primary))
                p_render->local_to_world = object.world_transform;
            if (rendered_object_simple* p_render = scene.get(object.render_simple))
                p_render->local_to_world = object.world_transform;
        }
    }

private:
    auto tick_recursive(handle_game_object handle, const glm::mat4& parent_world) noexcept -> void {
        game_object* p_object = m_objects.get(handle);
        if (!p_object)
            return;

        p_object->world_transform = parent_world * p_object->local_transform.matrix();
        const glm::mat4 world = p_object->world_transform;
        for (handle_game_object child : p_object->children)
            tick_recursive(child, world);
    }

    auto collect_subtree(handle_game_object handle,
                         std::vector<handle_game_object>& out_subtree,
                         destroyed_render_handles& out_render) const -> void {
        const game_object* p_object = m_objects.get(handle);
        if (!p_object)
            return;

        out_subtree.push_back(handle);
        if (p_object->render_primary)
            out_render.v_primary.push_back(p_object->render_primary);
        if (p_object->render_simple)
            out_render.v_simple.push_back(p_object->render_simple);

        // Copy before recursing: destroy() will later swap-remove pool slots for handles
        // collected here, which must never invalidate a children list we're still iterating.
        const std::vector<handle_game_object> children = p_object->children;
        for (handle_game_object child : children)
            collect_subtree(child, out_subtree, out_render);
    }

    auto unlink(handle_game_object handle, handle_game_object parent) noexcept -> void {
        if (game_object* p_parent = m_objects.get(parent)) {
            auto& siblings = p_parent->children;
            siblings.erase(std::remove(siblings.begin(), siblings.end(), handle), siblings.end());
        } else {
            m_roots.erase(std::remove(m_roots.begin(), m_roots.end(), handle), m_roots.end());
        }
    }

    // True if candidate_ancestor is a strict ancestor of handle (walks handle's parent chain).
    auto wz_ancestor(handle_game_object candidate_ancestor, handle_game_object handle) const noexcept -> bool {
        handle_game_object cursor = handle;
        while (const game_object* p_cursor = m_objects.get(cursor)) {
            if (p_cursor->parent == candidate_ancestor)
                return true;
            cursor = p_cursor->parent;
        }
        return false;
    }

    compact_pool<game_object, handle_game_object> m_objects;
    std::vector<handle_game_object>                      m_roots;
};
