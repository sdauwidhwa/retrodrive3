#pragma once

#include "core/handle_pool.hpp"
#include "graphics/render_scene.hpp"
#include "physics/physics_world.hpp"


struct transform {
    glm::vec3 translation{0.0f, 0.0f, 0.0f};
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
    glm::vec3 scale{1.0f, 1.0f, 1.0f};

    auto matrix() const noexcept -> glm::mat4 {
        auto result = glm::translate(glm::mat4{1.0f}, translation) * glm::mat4_cast(rotation);
        return glm::scale(result, scale);
    }
};

struct tag_client_game_object {};
using handle_client_game_object = compact_handle<tag_client_game_object>;

struct client_game_object {
    // High-precision translation shared by an entire rooted transform tree. object_to_anchor and
    // every local transform remain small float matrices relative to this anchor. The pair
    // (world_anchor, object_to_anchor) is the authoritative world pose; neither member alone is.
    glm::dvec3                             world_anchor{0.0};
    glm::dvec3                             previous_world_anchor{0.0};
    transform                              local_transform;
    // Snapshotted once per gameplay tick, before that tick's physics/game logic mutates
    // local_transform — lets sync_render_transforms blend "where this was" toward "where this is
    // now" for whatever fraction of a tick the current render frame lands on. Never read by
    // gameplay logic itself, only by rendering.
    transform                              previous_local_transform;
    glm::mat4                              object_to_anchor{1.0f};
    handle_client_game_object              parent;
    std::vector<handle_client_game_object> children;
    handle_rendered_object_primary         render_primary;
    handle_rendered_object_simple          render_simple;
    handle_rigid_body                      physics_body;
};

struct destroyed_subtree_handles {
    std::vector<handle_rendered_object_primary> v_primary;
    std::vector<handle_rendered_object_simple>  v_simple;
    std::vector<handle_rigid_body>              v_physics;
};

// Whether a local_transform change should be visible to render interpolation as motion or not.
// continuous (the default) leaves previous_local_transform alone, so sync_render_transforms
// blends smoothly from wherever the object last was — the right choice for anything that moves
// tick-to-tick (physics, scripted animation, ...). teleport snaps previous_local_transform to
// match immediately, so the object simply appears at the new pose on the very next rendered frame
// with no blend — the right choice for an instant reposition (spawning, respawning, a portal,
// ...), where blending from the old/default pose would show a spurious "flying in" motion.
enum class transform_change_kind : std::uint8_t {
    continuous,
    teleport,
};

// Client-local component/transform tree. These pool handles identify presentation objects only;
// network-visible identities are designated by the server and mapped to client objects separately.
class client_game_object_registry {
public:
    auto create(transform local = {}, handle_client_game_object parent = {}, glm::dvec3 world_anchor = glm::dvec3{0.0}) -> handle_client_game_object {
        client_game_object object;
        if (const client_game_object* p_parent = m_objects.get(parent))
            world_anchor = p_parent->world_anchor;
        object.world_anchor                    = world_anchor;
        object.previous_world_anchor           = world_anchor;
        object.local_transform                 = local;
        object.previous_local_transform        = local; // so its first rendered frame doesn't lerp in from a default pose
        const handle_client_game_object handle = m_objects.create(std::move(object));

        if (client_game_object* p_parent = m_objects.get(parent)) {
            p_parent->children.push_back(handle);
            m_objects.get(handle)->parent = parent;
        } else {
            m_roots.push_back(handle);
        }
        return handle;
    }

    // The general entry point for moving an object going forward — see transform_change_kind for
    // what continuous vs teleport actually changes. Silently no-ops on a dead handle, matching
    // this registry's existing convention elsewhere.
    auto set_local_transform(handle_client_game_object handle, const transform& local, transform_change_kind kind = transform_change_kind::continuous) noexcept
        -> void {
        client_game_object* p_object = m_objects.get(handle);
        if (!p_object)
            return;

        p_object->local_transform = local;
        if (kind == transform_change_kind::teleport)
            p_object->previous_local_transform = local;
    }

    // Root anchors are the high-precision part of a world pose. Children inherit their root's
    // anchor during tick(); setting a child anchor directly would be overwritten and is therefore
    // rejected. Teleports suppress interpolation across the large coordinate jump.
    auto set_world_anchor(handle_client_game_object handle,
                          glm::dvec3                world_anchor,
                          transform_change_kind     kind = transform_change_kind::continuous) noexcept -> void {
        client_game_object* p_object = m_objects.get(handle);
        if (!p_object || p_object->parent)
            return;
        p_object->world_anchor = world_anchor;
        if (kind == transform_change_kind::teleport)
            p_object->previous_world_anchor = world_anchor;
    }

    // Destroys handle and its whole subtree. Any render objects the subtree carried are detached
    // and destroyed too — the caller never sees a render handle and never touches render_scene
    // directly; this is the one place that bridges the two. render_scene itself won't necessarily
    // free the underlying pool slot immediately (see render_scene::destroy()'s own comment — it
    // defers to whenever the renderer proves no in-flight GPU work can still reference it), but
    // that's purely an internal render_scene/renderer timing detail: every client_game_object's own
    // render_primary/render_simple/physics_body field is invalidated right here, immediately, so
    // anything that reaches a render object or rigid body *through* client_game_object (the intended
    // path) sees the detachment as final the instant this call returns.
    auto destroy(handle_client_game_object handle, render_scene& scene, physics_world& physics) noexcept -> void {
        if (!m_objects.wz_alive(handle))
            return;

        // object_pool now owns each object as its own heap allocation, so destroying one handle
        // never relocates another live client_game_object elsewhere in the pool — a client_game_object* stays
        // valid across any number of other destroy() calls. Subtree collection still happens
        // read-only before any mutation purely because collect_subtree walks live children lists
        // that destroy() is about to invalidate, not because of pool relocation.
        std::vector<handle_client_game_object> subtree;
        destroyed_subtree_handles              orphaned;
        collect_subtree(handle, subtree, orphaned);

        const handle_client_game_object parent = m_objects.get(handle)->parent;
        unlink(handle, parent);

        for (handle_client_game_object member : subtree)
            m_objects.destroy(member);

        for (handle_rendered_object_primary render_handle : orphaned.v_primary)
            scene.destroy(render_handle);
        for (handle_rendered_object_simple render_handle : orphaned.v_simple)
            scene.destroy(render_handle);
        for (handle_rigid_body physics_handle : orphaned.v_physics)
            physics.destroy(physics_handle);
    }

    // Re-parents child under new_parent (or to root, if new_parent is invalid — this is how
    // "unparent" is expressed; there's no separate method for it). Silently no-ops on a dead
    // child/new_parent or a re-parent that would create a cycle, matching object_pool's existing
    // convention of silently no-op'ing on a dead handle rather than throwing.
    auto set_parent(handle_client_game_object child, handle_client_game_object new_parent) noexcept -> void {
        if (!m_objects.wz_alive(child))
            return;
        if (new_parent.wz_valid() && !m_objects.wz_alive(new_parent))
            return;
        if (new_parent.wz_valid() && (new_parent == child || wz_ancestor(child, new_parent)))
            return;

        const handle_client_game_object old_parent = m_objects.get(child)->parent;
        unlink(child, old_parent);

        if (client_game_object* p_new_parent = m_objects.get(new_parent)) {
            p_new_parent->children.push_back(child);
            m_objects.get(child)->parent = new_parent;
        } else {
            m_objects.get(child)->parent = {};
            m_roots.push_back(child);
        }
    }

    auto get(handle_client_game_object handle) noexcept -> client_game_object* {
        return m_objects.get(handle);
    }

    auto get(handle_client_game_object handle) const noexcept -> const client_game_object* {
        return m_objects.get(handle);
    }

    // Absolute double-precision position of the object's origin. This is the canonical helper for
    // gameplay systems that need a world point; directly casting object_to_anchor's translation to
    // a "world" position would silently discard the root anchor.
    auto world_position(handle_client_game_object handle) const noexcept -> glm::dvec3 {
        const client_game_object* p_object = m_objects.get(handle);
        if (!p_object)
            return {};
        return p_object->world_anchor + glm::dvec3{glm::vec3{p_object->object_to_anchor[3]}};
    }

    // Called once per gameplay tick, before that tick's physics/game logic mutates
    // local_transform — captures "where things were" so sync_render_transforms can later blend
    // toward "where things are now" at whatever fraction of a tick the render frame lands on.
    auto snapshot_previous_transforms() noexcept -> void {
        for (client_game_object& object : m_objects.items()) {
            object.previous_world_anchor    = object.world_anchor;
            object.previous_local_transform = object.local_transform;
        }
    }

    // Pre-order DFS from the roots: every parent's object_to_anchor is finalized before its
    // children are visited. Always recomputes every object rather than dirty-flagging — expected
    // counts (ship parts) are tens to hundreds, not millions, so this isn't worth the complexity
    // yet. No dependency on rendering types; see sync_render_transforms for that half. This is the
    // crisp, authoritative, non-interpolated pose. Gameplay that needs an absolute point should
    // use world_position(); gameplay that needs orientation/scale reads object_to_anchor together
    // with world_anchor. The interpolated pose below exists purely for presentation.
    auto tick() noexcept -> void {
        for (handle_client_game_object root : m_roots) {
            if (const client_game_object* p_root = m_objects.get(root))
                tick_recursive(root, glm::mat4{1.0f}, p_root->world_anchor);
        }
    }

    // Separate from tick() specifically so transform propagation has no render_scene dependency.
    // Unlike tick(), this recomputes world position from an *interpolated* local_transform (blend
    // of previous_local_transform -> local_transform at fraction `alpha` of the current gameplay
    // tick) rather than reading the authoritative object_to_anchor directly — smooths motion for a
    // render rate that doesn't line up with the fixed gameplay tick rate, without ever feeding
    // interpolated data back into gameplay's own state. Recomposes the tree fresh each call rather
    // than decomposing object_to_anchor's mat4, which can hold shear (rotated parent + non-uniform
    // scale) that a TRS lerp/slerp couldn't reconstruct correctly.
    auto sync_render_transforms(render_scene& scene, float alpha) const noexcept -> void {
        for (handle_client_game_object root : m_roots) {
            if (const client_game_object* p_root = m_objects.get(root)) {
                const glm::dvec3 interpolated_anchor =
                    glm::mix(p_root->previous_world_anchor, p_root->world_anchor, static_cast<double>(alpha));
                sync_render_transforms_recursive(root, glm::mat4{1.0f}, interpolated_anchor, alpha, scene);
            }
        }
    }

    // Mirrors sync_render_transforms but runs the other direction and *before* tick(): physics is
    // the authoritative source for a physics-driven object's pose, so its transform flows into
    // local_transform (translation/rotation only — Jolt has no notion of scale, and hands back
    // a vector+quaternion directly with no matrix decomposition needed), then tick() composes
    // that into object_to_anchor exactly like any other object. Physics bodies are local to one
    // simulation origin and therefore only drive roots; a body accidentally attached to a child
    // is ignored instead of combining two unrelated coordinate frames.
    auto sync_physics_transforms(const physics_world& physics) noexcept -> void {
        for (client_game_object& object : m_objects.items()) {
            if (!object.physics_body || object.parent)
                continue;
            const physics_world::rigid_body_transform pose = physics.get_transform(object.physics_body);
            object.world_anchor                            = physics.world_origin();
            object.local_transform.translation             = pose.position;
            object.local_transform.rotation                = pose.rotation;
        }
    }

private:
    auto tick_recursive(handle_client_game_object handle, const glm::mat4& parent_to_anchor, const glm::dvec3& world_anchor) noexcept -> void {
        client_game_object* p_object = m_objects.get(handle);
        if (!p_object)
            return;

        p_object->world_anchor           = world_anchor;
        p_object->object_to_anchor       = parent_to_anchor * p_object->local_transform.matrix();
        const glm::mat4 object_to_anchor = p_object->object_to_anchor;
        for (handle_client_game_object child : p_object->children)
            tick_recursive(child, object_to_anchor, world_anchor);
    }

    auto sync_render_transforms_recursive(handle_client_game_object handle,
                                          const glm::mat4&          parent_to_anchor,
                                          const glm::dvec3&         world_anchor,
                                          float                     alpha,
                                          render_scene&             scene) const noexcept -> void {
        const client_game_object* p_object = m_objects.get(handle);
        if (!p_object)
            return;

        const transform interpolated{
            .translation = glm::mix(p_object->previous_local_transform.translation, p_object->local_transform.translation, alpha),
            .rotation    = glm::slerp(p_object->previous_local_transform.rotation, p_object->local_transform.rotation, alpha),
            .scale       = glm::mix(p_object->previous_local_transform.scale, p_object->local_transform.scale, alpha),
        };
        const glm::mat4 object_to_anchor = parent_to_anchor * interpolated.matrix();

        if (rendered_object_primary* p_render = scene.get(p_object->render_primary)) {
            p_render->world_anchor    = world_anchor;
            p_render->local_to_anchor = object_to_anchor;
        }
        if (rendered_object_simple* p_render = scene.get(p_object->render_simple))
            p_render->local_to_world = object_to_anchor;

        for (handle_client_game_object child : p_object->children)
            sync_render_transforms_recursive(child, object_to_anchor, world_anchor, alpha, scene);
    }

    auto collect_subtree(handle_client_game_object               handle,
                         std::vector<handle_client_game_object>& out_subtree,
                         destroyed_subtree_handles&              out_render) -> void {
        client_game_object* p_object = m_objects.get(handle);
        if (!p_object)
            return;

        out_subtree.push_back(handle);
        // Collect the handle value, then immediately invalidate the object's own field — the
        // handle is already copied into out_render by this point, so clearing the source loses
        // nothing, and it's what lets destroy() guarantee the detachment looks final right away
        // regardless of when render_scene/physics_world actually get around to freeing it.
        if (p_object->render_primary) {
            out_render.v_primary.push_back(p_object->render_primary);
            p_object->render_primary = {};
        }
        if (p_object->render_simple) {
            out_render.v_simple.push_back(p_object->render_simple);
            p_object->render_simple = {};
        }
        if (p_object->physics_body) {
            out_render.v_physics.push_back(p_object->physics_body);
            p_object->physics_body = {};
        }

        // Copy before recursing: keeps this loop independent of p_object->children's own storage
        // for the rest of the walk, rather than relying on the recursive calls below never
        // touching it.
        const std::vector<handle_client_game_object> children = p_object->children;
        for (handle_client_game_object child : children)
            collect_subtree(child, out_subtree, out_render);
    }

    auto unlink(handle_client_game_object handle, handle_client_game_object parent) noexcept -> void {
        if (client_game_object* p_parent = m_objects.get(parent)) {
            auto& siblings = p_parent->children;
            siblings.erase(std::remove(siblings.begin(), siblings.end(), handle), siblings.end());
        } else {
            m_roots.erase(std::remove(m_roots.begin(), m_roots.end(), handle), m_roots.end());
        }
    }

    // True if candidate_ancestor is a strict ancestor of handle (walks handle's parent chain).
    auto wz_ancestor(handle_client_game_object candidate_ancestor, handle_client_game_object handle) const noexcept -> bool {
        handle_client_game_object cursor = handle;
        while (const client_game_object* p_cursor = m_objects.get(cursor)) {
            if (p_cursor->parent == candidate_ancestor)
                return true;
            cursor = p_cursor->parent;
        }
        return false;
    }

    object_pool<client_game_object, handle_client_game_object> m_objects;
    std::vector<handle_client_game_object>                     m_roots;
};
