#pragma once

#include "engine/core/handle_pool.hpp"

#include <btBulletDynamicsCommon.h>

#include <memory>

#include <glm/ext/quaternion_float.hpp>
#include <glm/ext/vector_float3.hpp>

struct tag_rigid_body {};
using handle_rigid_body = compact_handle<tag_rigid_body>;

// Non-owning: the caller keeps a btCollisionShape alive for as long as any body created against
// it exists, same as it already owns mesh/material upload lifetime for rendering. A shape is
// normally shared across many bodies (e.g. every spawned cylinder in the stress test shares one
// btCylinderShape), so physics_world has no business owning it.
inline auto make_cylinder_shape(float radius, float half_length) -> std::unique_ptr<btCollisionShape> {
    return std::make_unique<btCylinderShape>(btVector3(radius, half_length, radius));
}

inline auto make_static_plane_shape(glm::vec3 normal, float plane_constant) -> std::unique_ptr<btCollisionShape> {
    return std::make_unique<btStaticPlaneShape>(btVector3(normal.x, normal.y, normal.z), plane_constant);
}

// Thin wrapper around a Bullet3 btDiscreteDynamicsWorld. Rigid bodies are referenced by
// handle_rigid_body (index + generation), same compact_handle/object_pool idiom as every other
// handle in this engine, so game_object can hold one directly alongside render_primary/simple.
class physics_world {
public:
    struct rigid_body_transform {
        glm::vec3 position{0.0f};
        glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
    };

    physics_world() = default;
    ~physics_world() {
        reset();
    }

    physics_world(const physics_world&)                    = delete;
    auto operator=(const physics_world&) -> physics_world& = delete;
    physics_world(physics_world&&)                         = delete;
    auto operator=(physics_world&&) -> physics_world&      = delete;

    auto initialize(glm::vec3 gravity) -> void {
        m_collision_config = std::make_unique<btDefaultCollisionConfiguration>();
        m_dispatcher       = std::make_unique<btCollisionDispatcher>(m_collision_config.get());
        m_broadphase       = std::make_unique<btDbvtBroadphase>();
        m_solver           = std::make_unique<btSequentialImpulseConstraintSolver>();
        m_world            = std::make_unique<btDiscreteDynamicsWorld>(
            m_dispatcher.get(),
            m_broadphase.get(),
            m_solver.get(),
            m_collision_config.get());
        m_world->setGravity(btVector3(gravity.x, gravity.y, gravity.z));
    }

    // The caller (gameplay_tick's fixed-timestep accumulator, see app.cpp) always passes exactly
    // one fixed gameplay-tick's worth of dt here, never a larger/variable one — so Bullet's own
    // multi-substep catch-up headroom (maxSubSteps > 1, for when dt exceeds its internal fixed
    // step) is never needed; maxSubSteps=1 performs exactly one internal step of size dt.
    auto step(float dt) -> void {
        if (m_world)
            m_world->stepSimulation(dt, 1);
    }

    // shape is non-owning (see make_*_shape above) — must outlive every body created against it.
    // mass == 0 creates a static body (infinite mass, never moved by the simulation).
    auto create_rigid_body(btCollisionShape* shape, float mass, const glm::vec3& position, const glm::quat& rotation) -> handle_rigid_body {
        btVector3 local_inertia{0.0f, 0.0f, 0.0f};
        if (mass > 0.0f)
            shape->calculateLocalInertia(mass, local_inertia);

        // btQuaternion is (x,y,z,w); glm::quat is (w,x,y,z) — easy to transpose by accident.
        const btTransform start_transform(
            btQuaternion(rotation.x, rotation.y, rotation.z, rotation.w),
            btVector3(position.x, position.y, position.z));

        auto                                           motion_state = std::make_unique<btDefaultMotionState>(start_transform);
        const btRigidBody::btRigidBodyConstructionInfo construction_info(mass, motion_state.get(), shape, local_inertia);
        auto                                           body = std::make_unique<btRigidBody>(construction_info);
        m_world->addRigidBody(body.get());

        return m_bodies.create({.body = std::move(body), .motion_state = std::move(motion_state)});
    }

    // Immediate, unlike render_scene::destroy() — Bullet's stepSimulation is synchronous CPU
    // work, so there's no in-flight-GPU-style hazard requiring a deferred flush here.
    auto destroy(handle_rigid_body handle) noexcept -> void {
        if (rigid_body_entry* entry = m_bodies.get(handle))
            m_world->removeRigidBody(entry->body.get());
        m_bodies.destroy(handle);
    }

    // Returns a default (origin, identity) transform for a dead handle, matching this codebase's
    // existing silent-no-op convention for dead handles elsewhere (object_pool::get, etc.).
    auto get_transform(handle_rigid_body handle) const noexcept -> rigid_body_transform {
        const rigid_body_entry* entry = m_bodies.get(handle);
        if (!entry || !entry->body)
            return {};

        const btTransform&  world_transform = entry->body->getWorldTransform();
        const btVector3&    origin          = world_transform.getOrigin();
        const btQuaternion& rotation        = world_transform.getRotation();
        return {
            .position = glm::vec3{origin.x(), origin.y(), origin.z()},
            .rotation = glm::quat{rotation.w(), rotation.x(), rotation.y(), rotation.z()},
        };
    }

    auto reset() noexcept -> void {
        if (m_world) {
            for (rigid_body_entry& entry : m_bodies.items()) {
                if (entry.body)
                    m_world->removeRigidBody(entry.body.get());
            }
        }
        m_bodies.clear();
        m_world.reset();
        m_solver.reset();
        m_broadphase.reset();
        m_dispatcher.reset();
        m_collision_config.reset();
    }

private:
    struct rigid_body_entry {
        std::unique_ptr<btRigidBody>   body;
        std::unique_ptr<btMotionState> motion_state;
    };

    std::unique_ptr<btDefaultCollisionConfiguration>     m_collision_config;
    std::unique_ptr<btCollisionDispatcher>               m_dispatcher;
    std::unique_ptr<btDbvtBroadphase>                    m_broadphase;
    std::unique_ptr<btSequentialImpulseConstraintSolver> m_solver;
    std::unique_ptr<btDiscreteDynamicsWorld>             m_world;
    object_pool<rigid_body_entry, handle_rigid_body>     m_bodies;
};
