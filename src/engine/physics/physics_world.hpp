#pragma once

#include "engine/core/handle_pool.hpp"

#include <btBulletDynamicsCommon.h>

#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

#include <glm/common.hpp>
#include <glm/ext/quaternion_float.hpp>
#include <glm/ext/vector_double3.hpp>
#include <glm/ext/vector_float3.hpp>

struct tag_rigid_body {};
using handle_rigid_body = compact_handle<tag_rigid_body>;

struct tag_static_triangle_mesh_collision {};
using handle_static_triangle_mesh_collision = compact_handle<tag_static_triangle_mesh_collision>;

// Terrain meshes use chunk-local float vertices but an absolute double-precision placement. The
// spans are consumed synchronously: physics_world copies both arrays before this call returns, so
// meshing-job output can be released immediately afterwards.
struct static_triangle_mesh_collision_desc {
    std::span<const glm::vec3>     vertices;
    std::span<const std::uint32_t> indices;
    glm::dvec3                     world_position{0.0};
    glm::quat                      rotation{1.0f, 0.0f, 0.0f, 0.0f};
};

class physics_world;

// The expensive, world-independent half of a static terrain collider. It is move-only so the
// Bullet mesh interface can keep stable pointers into its copied vertex/index storage. Preparing
// one does not touch a btDynamicsWorld and may therefore run on a terrain worker thread; move it
// into physics_world only for the short install/replacement phase on the physics thread.
class prepared_static_triangle_mesh_collision {
public:
    prepared_static_triangle_mesh_collision()  = default;
    ~prepared_static_triangle_mesh_collision() = default;

    prepared_static_triangle_mesh_collision(const prepared_static_triangle_mesh_collision&) = delete;
    auto operator=(const prepared_static_triangle_mesh_collision&)
        -> prepared_static_triangle_mesh_collision&                                             = delete;
    prepared_static_triangle_mesh_collision(prepared_static_triangle_mesh_collision&&) noexcept = default;
    auto operator=(prepared_static_triangle_mesh_collision&&) noexcept
        -> prepared_static_triangle_mesh_collision& = default;

    explicit operator bool() const noexcept {
        return static_cast<bool>(m_storage);
    }

private:
    friend class physics_world;

    struct storage {
        glm::dvec3                                  world_position{0.0};
        glm::quat                                   rotation{1.0f, 0.0f, 0.0f, 0.0f};
        std::vector<btScalar>                       vertex_components;
        std::vector<int>                            indices;
        std::unique_ptr<btTriangleIndexVertexArray> mesh_interface;
        std::unique_ptr<btBvhTriangleMeshShape>     shape;
    };

    std::unique_ptr<storage> m_storage;
};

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

// Thin wrapper around a Bullet3 btDiscreteDynamicsWorld. Bullet coordinates are deliberately
// local floats; m_world_origin supplies their absolute double-precision origin. All mutation is
// synchronous and must happen on the physics thread, outside step(). Applies zero gravity — there
// is no uniform or position-dependent gravity API; see docs/main.md's "Gravity and Temperature"
// for the deferred design this would eventually implement.
class physics_world {
public:
    struct rigid_body_transform {
        glm::vec3 position{0.0f};
        glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
    };

    struct rigid_body_world_transform {
        glm::dvec3 position{0.0};
        glm::quat  rotation{1.0f, 0.0f, 0.0f, 0.0f};
    };

    physics_world() = default;
    ~physics_world() {
        reset();
    }

    physics_world(const physics_world&)                    = delete;
    auto operator=(const physics_world&) -> physics_world& = delete;
    physics_world(physics_world&&)                         = delete;
    auto operator=(physics_world&&) -> physics_world&      = delete;

    // world_origin is the absolute coordinate represented by Bullet's local origin and defaults to
    // zero. False rejects invalid input without disturbing an already-initialized world.
    auto initialize(glm::dvec3 world_origin = glm::dvec3{0.0}) -> bool {
        if (!wz_finite(world_origin))
            return false;

        reset();
        m_world_origin     = world_origin;
        m_collision_config = std::make_unique<btDefaultCollisionConfiguration>();
        m_dispatcher       = std::make_unique<btCollisionDispatcher>(m_collision_config.get());
        m_broadphase       = std::make_unique<btDbvtBroadphase>();
        m_solver           = std::make_unique<btSequentialImpulseConstraintSolver>();
        m_world            = std::make_unique<btDiscreteDynamicsWorld>(
            m_dispatcher.get(),
            m_broadphase.get(),
            m_solver.get(),
            m_collision_config.get());
        m_world->setGravity(btVector3{0.0f, 0.0f, 0.0f});
        return true;
    }

    auto world_origin() const noexcept -> const glm::dvec3& {
        return m_world_origin;
    }

    auto world_to_local(const glm::dvec3& world_position) const -> glm::vec3 {
        glm::vec3 local_position;
        if (!try_world_to_local(world_position, local_position))
            throw std::invalid_argument("world position is non-finite or not representable by Bullet");
        return local_position;
    }

    auto local_to_world(const glm::vec3& local_position) const -> glm::dvec3 {
        if (!wz_finite(local_position))
            throw std::invalid_argument("local Bullet position is non-finite");
        const glm::dvec3 world_position = m_world_origin + glm::dvec3{local_position};
        if (!wz_finite(world_position))
            throw std::overflow_error("local-to-world position conversion overflowed");
        return world_position;
    }

    // Uniformly translates every Bullet object so its absolute world position remains unchanged.
    // Contact caches are cleared and broadphase bounds refreshed because they contain local-space
    // coordinates from before the shift. Velocities and constraint-local frames are unchanged.
    auto rebase_world_origin(const glm::dvec3& new_world_origin) -> bool {
        if (!wz_finite(new_world_origin))
            return false;
        if (new_world_origin == m_world_origin)
            return true;
        if (!m_world) {
            m_world_origin = new_world_origin;
            return true;
        }

        const glm::dvec3 precise_local_shift = m_world_origin - new_world_origin;
        if (!wz_bullet_representable(precise_local_shift))
            return false;

        // Validate the complete operation before moving any object, keeping rejection atomic. An
        // individually representable shift can still overflow an already-large local transform or
        // AABB when the two are added.
        auto& objects = m_world->getCollisionObjectArray();
        for (int index = 0; index < objects.size(); ++index) {
            btCollisionObject* object = objects[index];
            btVector3          aabb_min;
            btVector3          aabb_max;
            object->getCollisionShape()->getAabb(object->getWorldTransform(), aabb_min, aabb_max);
            if (!wz_bullet_representable(to_double(object->getWorldTransform().getOrigin()) + precise_local_shift) ||
                !wz_bullet_representable(to_double(aabb_min) + precise_local_shift) ||
                !wz_bullet_representable(to_double(aabb_max) + precise_local_shift))
                return false;
        }

        const btVector3 local_shift = to_bullet(precise_local_shift);
        for (int index = 0; index < objects.size(); ++index) {
            btCollisionObject* object = objects[index];
            if (btRigidBody* body = btRigidBody::upcast(object)) {
                btTransform rebased  = body->getCenterOfMassTransform();
                rebased.getOrigin() += local_shift;
                // This deliberately snaps Bullet's interpolation transform too: rebasing is a
                // coordinate-system change, not physical motion across the intervening distance.
                body->setCenterOfMassTransform(rebased);
                body->setInterpolationWorldTransform(rebased);
                if (btMotionState* motion_state = body->getMotionState())
                    motion_state->setWorldTransform(rebased);
            } else {
                btTransform rebased  = object->getWorldTransform();
                rebased.getOrigin() += local_shift;
                object->setWorldTransform(rebased);
                object->setInterpolationWorldTransform(rebased);
            }
            m_world->updateSingleAabb(object);
        }

        for (int index = m_dispatcher->getNumManifolds() - 1; index >= 0; --index)
            m_dispatcher->clearManifold(m_dispatcher->getManifoldByIndexInternal(index));
        m_world->computeOverlappingPairs();
        m_world_origin = new_world_origin;
        return true;
    }

    // The caller (gameplay_tick's fixed-timestep accumulator, see app.cpp) passes one gameplay
    // tick. Supplying dt as Bullet's fixedTimeStep guarantees exactly one simulation step of that
    // size rather than accidentally falling back to Bullet's default 1/60 second step.
    auto step(float dt) -> void {
        if (!m_world || !std::isfinite(dt) || dt <= 0.0f)
            return;
        m_world->stepSimulation(dt, 1, dt);
    }

    // shape is non-owning (see make_*_shape above) — must outlive every body created against it.
    // mass == 0 creates a static body (infinite mass, never moved by the simulation).
    // linear_velocity seeds the body's initial velocity (e.g. a thrown/launched object) — plain
    // kinematics, unrelated to the gravity API removed above.
    auto create_rigid_body(btCollisionShape* shape,
                           float             mass,
                           const glm::vec3&  position,
                           const glm::quat&  rotation,
                           const glm::vec3&  linear_velocity = glm::vec3{0.0f}) -> handle_rigid_body {
        if (!m_world || !shape || !std::isfinite(mass) || mass < 0.0f || !wz_finite(position) || !wz_valid_rotation(rotation) ||
            !wz_finite(linear_velocity))
            return {};
        if (!wz_finite(local_to_world_unchecked(position)))
            return {};

        btVector3 local_inertia{0.0f, 0.0f, 0.0f};
        if (mass > 0.0f) {
            shape->calculateLocalInertia(mass, local_inertia);
            if (!wz_finite(local_inertia))
                return {};
        }

        // btQuaternion is (x,y,z,w); glm::quat is (w,x,y,z) — easy to transpose by accident.
        const glm::quat   normalized_rotation = normalize_rotation(rotation);
        const btTransform start_transform(
            btQuaternion(normalized_rotation.x, normalized_rotation.y, normalized_rotation.z, normalized_rotation.w),
            btVector3(position.x, position.y, position.z));

        auto                                           motion_state = std::make_unique<btDefaultMotionState>(start_transform);
        const btRigidBody::btRigidBodyConstructionInfo construction_info(mass, motion_state.get(), shape, local_inertia);
        auto                                           body = std::make_unique<btRigidBody>(construction_info);
        body->setLinearVelocity(to_bullet(glm::dvec3{linear_velocity}));

        btVector3 aabb_min;
        btVector3 aabb_max;
        body->getAabb(aabb_min, aabb_max);
        if (!wz_finite(aabb_min) || !wz_finite(aabb_max))
            return {};

        const handle_rigid_body handle = m_bodies.create({.body = std::move(body), .motion_state = std::move(motion_state)});
        m_world->addRigidBody(m_bodies.get(handle)->body.get());
        return handle;
    }

    auto create_rigid_body_world(btCollisionShape* shape,
                                 float             mass,
                                 const glm::dvec3& world_position,
                                 const glm::quat&  rotation,
                                 const glm::vec3&  linear_velocity = glm::vec3{0.0f}) -> handle_rigid_body {
        glm::vec3 local_position;
        if (!try_world_to_local(world_position, local_position))
            return {};
        return create_rigid_body(shape, mass, local_position, rotation, linear_velocity);
    }

    // Immediate, unlike render_scene::destroy() — Bullet's stepSimulation is synchronous CPU
    // work, so there's no in-flight-GPU-style hazard requiring a deferred flush here.
    auto destroy(handle_rigid_body handle) noexcept -> void {
        if (rigid_body_entry* entry = m_bodies.get(handle); entry && m_world)
            m_world->removeRigidBody(entry->body.get());
        m_bodies.destroy(handle);
    }

    // Read-only activation state for regression tests and gameplay diagnostics. A dead/static
    // handle reports false.
    auto wz_active(handle_rigid_body handle) const noexcept -> bool {
        const rigid_body_entry* entry = m_bodies.get(handle);
        return entry && entry->body && entry->body->getInvMass() != btScalar{0.0} && entry->body->isActive();
    }

    // Copies and validates the source arrays, then builds the expensive Bullet BVH without
    // touching this or any other dynamics world. This function is safe to run on a terrain worker
    // provided each worker owns its input spans for the duration of the call.
    static auto prepare_static_triangle_mesh_collision(const static_triangle_mesh_collision_desc& desc)
        -> prepared_static_triangle_mesh_collision {
        prepared_static_triangle_mesh_collision result;
        if (desc.vertices.empty() || desc.indices.empty() || desc.indices.size() % 3 != 0 ||
            !wz_finite(desc.world_position) || !wz_valid_rotation(desc.rotation))
            return result;
        if (desc.vertices.size() > static_cast<std::size_t>(std::numeric_limits<int>::max()) ||
            desc.vertices.size() > std::numeric_limits<std::size_t>::max() / 3 ||
            desc.indices.size() / 3 > static_cast<std::size_t>(std::numeric_limits<int>::max()))
            return result;
        for (std::uint32_t index : desc.indices) {
            if (index >= desc.vertices.size())
                return result;
        }

        glm::dvec3 bounds_min{desc.vertices.front()};
        glm::dvec3 bounds_max{desc.vertices.front()};
        for (const glm::vec3& vertex : desc.vertices) {
            if (!wz_finite(vertex))
                return result;
            const glm::dvec3 precise_vertex{vertex};
            bounds_min = glm::min(bounds_min, precise_vertex);
            bounds_max = glm::max(bounds_max, precise_vertex);
        }
        if (!wz_bullet_representable(bounds_min) || !wz_bullet_representable(bounds_max) ||
            !wz_bullet_representable(bounds_max - bounds_min))
            return result;

        auto storage            = std::make_unique<prepared_static_triangle_mesh_collision::storage>();
        storage->world_position = desc.world_position;
        storage->rotation       = normalize_rotation(desc.rotation);
        storage->vertex_components.reserve(desc.vertices.size() * 3);
        for (const glm::vec3& vertex : desc.vertices) {
            storage->vertex_components.push_back(static_cast<btScalar>(vertex.x));
            storage->vertex_components.push_back(static_cast<btScalar>(vertex.y));
            storage->vertex_components.push_back(static_cast<btScalar>(vertex.z));
        }
        storage->indices.reserve(desc.indices.size());
        for (std::uint32_t index : desc.indices)
            storage->indices.push_back(static_cast<int>(index));

        storage->mesh_interface = std::make_unique<btTriangleIndexVertexArray>(
            static_cast<int>(desc.indices.size() / 3),
            storage->indices.data(),
            static_cast<int>(3 * sizeof(int)),
            static_cast<int>(desc.vertices.size()),
            storage->vertex_components.data(),
            static_cast<int>(3 * sizeof(btScalar)));
        storage->shape   = std::make_unique<btBvhTriangleMeshShape>(storage->mesh_interface.get(), true, true);
        result.m_storage = std::move(storage);
        return result;
    }

    // Physics-thread install of an already-prepared collider. Ownership is consumed even when its
    // absolute placement is not representable relative to the current Bullet origin.
    auto create_static_triangle_mesh_collision(prepared_static_triangle_mesh_collision prepared)
        -> handle_static_triangle_mesh_collision {
        if (!m_world)
            return {};
        auto resource = install_static_triangle_mesh_collision(std::move(prepared));
        if (!resource)
            return {};

        btVector3 affected_min;
        btVector3 affected_max;
        resource->body->getAabb(affected_min, affected_max);
        const handle_static_triangle_mesh_collision handle =
            m_static_triangle_mesh_collisions.create({.resource = std::move(resource)});
        m_world->addRigidBody(m_static_triangle_mesh_collisions.get(handle)->resource->body.get());
        wake_dynamic_bodies_overlapping(affected_min, affected_max);
        return handle;
    }

    // Convenience path for callers that do not need off-thread preparation.
    auto create_static_triangle_mesh_collision(const static_triangle_mesh_collision_desc& desc)
        -> handle_static_triangle_mesh_collision {
        return create_static_triangle_mesh_collision(prepare_static_triangle_mesh_collision(desc));
    }

    // Physics-thread replacement consumes a prepared BVH. Failure leaves the old collider and
    // stable handle intact; success wakes bodies overlapping either the retired or new AABB.
    auto replace_static_triangle_mesh_collision(handle_static_triangle_mesh_collision   handle,
                                                prepared_static_triangle_mesh_collision prepared) -> bool {
        static_triangle_mesh_collision_entry* entry = m_static_triangle_mesh_collisions.get(handle);
        if (!entry || !m_world)
            return false;
        auto replacement = install_static_triangle_mesh_collision(std::move(prepared));
        if (!replacement)
            return false;

        btVector3 retired_min;
        btVector3 retired_max;
        btVector3 replacement_min;
        btVector3 replacement_max;
        entry->resource->body->getAabb(retired_min, retired_max);
        replacement->body->getAabb(replacement_min, replacement_max);

        auto retired = std::move(entry->resource);
        m_world->addRigidBody(replacement->body.get());
        m_world->removeRigidBody(retired->body.get());
        entry->resource = std::move(replacement);
        wake_dynamic_bodies_overlapping(retired_min, retired_max);
        wake_dynamic_bodies_overlapping(replacement_min, replacement_max);
        // retired dies here, after Bullet has dropped every reference to its body. Its declared
        // member order then destroys body before the prepared shape/interface/backing arrays.
        return true;
    }

    // Convenience replacement preserves the old API while doing preparation synchronously.
    auto replace_static_triangle_mesh_collision(handle_static_triangle_mesh_collision      handle,
                                                const static_triangle_mesh_collision_desc& desc) -> bool {
        if (!m_static_triangle_mesh_collisions.get(handle) || !m_world)
            return false;
        return replace_static_triangle_mesh_collision(handle, prepare_static_triangle_mesh_collision(desc));
    }

    auto destroy(handle_static_triangle_mesh_collision handle) noexcept -> void {
        if (static_triangle_mesh_collision_entry* entry = m_static_triangle_mesh_collisions.get(handle); entry && m_world) {
            btVector3 affected_min;
            btVector3 affected_max;
            entry->resource->body->getAabb(affected_min, affected_max);
            m_world->removeRigidBody(entry->resource->body.get());
            wake_dynamic_bodies_overlapping(affected_min, affected_max);
        }
        m_static_triangle_mesh_collisions.destroy(handle);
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

    auto get_world_transform(handle_rigid_body handle) const noexcept -> rigid_body_world_transform {
        const rigid_body_entry* entry = m_bodies.get(handle);
        if (!entry || !entry->body)
            return {};

        const btTransform&  local_transform = entry->body->getWorldTransform();
        const btQuaternion& rotation        = local_transform.getRotation();
        return {
            .position = local_to_world_unchecked(from_bullet(local_transform.getOrigin())),
            .rotation = glm::quat{rotation.w(), rotation.x(), rotation.y(), rotation.z()},
        };
    }

    auto reset() noexcept -> void {
        if (m_world) {
            for (rigid_body_entry& entry : m_bodies.items()) {
                if (entry.body)
                    m_world->removeRigidBody(entry.body.get());
            }
            for (static_triangle_mesh_collision_entry& entry : m_static_triangle_mesh_collisions.items()) {
                if (entry.resource && entry.resource->body)
                    m_world->removeRigidBody(entry.resource->body.get());
            }
        }
        m_bodies.clear();
        m_static_triangle_mesh_collisions.clear();
        m_world.reset();
        m_solver.reset();
        m_broadphase.reset();
        m_dispatcher.reset();
        m_collision_config.reset();
        m_world_origin = glm::dvec3{0.0};
    }

private:
    struct rigid_body_entry {
        std::unique_ptr<btRigidBody>   body;
        std::unique_ptr<btMotionState> motion_state;
    };

    struct static_triangle_mesh_collision_resource {
        // Reverse destruction releases the body first; prepared then releases shape -> interface
        // -> backing arrays through its single, pointer-stable storage allocation.
        prepared_static_triangle_mesh_collision prepared;
        std::unique_ptr<btRigidBody>            body;
    };

    struct static_triangle_mesh_collision_entry {
        // The extra allocation makes replacement safe: moving this pointer never move-assigns
        // backing vectors out from under the still-live Bullet mesh interface/shape.
        std::unique_ptr<static_triangle_mesh_collision_resource> resource;
    };

    static auto to_bullet(const glm::dvec3& value) noexcept -> btVector3 {
        return btVector3{
            static_cast<btScalar>(value.x),
            static_cast<btScalar>(value.y),
            static_cast<btScalar>(value.z),
        };
    }

    static auto from_bullet(const btVector3& value) noexcept -> glm::vec3 {
        return glm::vec3{value.x(), value.y(), value.z()};
    }

    static auto to_double(const btVector3& value) noexcept -> glm::dvec3 {
        return glm::dvec3{
            static_cast<double>(value.x()),
            static_cast<double>(value.y()),
            static_cast<double>(value.z()),
        };
    }

    static auto wz_finite(const glm::vec3& value) noexcept -> bool {
        return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
    }

    static auto wz_finite(const glm::dvec3& value) noexcept -> bool {
        return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
    }

    static auto wz_finite(const glm::quat& value) noexcept -> bool {
        return std::isfinite(value.w) && std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
    }

    static auto wz_finite(const btVector3& value) noexcept -> bool {
        return std::isfinite(static_cast<double>(value.x())) && std::isfinite(static_cast<double>(value.y())) &&
               std::isfinite(static_cast<double>(value.z()));
    }

    static auto wz_bullet_representable(double value) noexcept -> bool {
        constexpr double limit = static_cast<double>(std::numeric_limits<btScalar>::max());
        return std::isfinite(value) && value >= -limit && value <= limit;
    }

    static auto wz_bullet_representable(const glm::dvec3& value) noexcept -> bool {
        return wz_bullet_representable(value.x) && wz_bullet_representable(value.y) && wz_bullet_representable(value.z);
    }

    static auto wz_valid_rotation(const glm::quat& rotation) noexcept -> bool {
        if (!wz_finite(rotation))
            return false;
        const double length_squared = static_cast<double>(rotation.w) * rotation.w + static_cast<double>(rotation.x) * rotation.x +
                                      static_cast<double>(rotation.y) * rotation.y + static_cast<double>(rotation.z) * rotation.z;
        return std::isfinite(length_squared) && length_squared > static_cast<double>(std::numeric_limits<float>::epsilon());
    }

    static auto normalize_rotation(const glm::quat& rotation) noexcept -> glm::quat {
        const double length_squared = static_cast<double>(rotation.w) * rotation.w + static_cast<double>(rotation.x) * rotation.x +
                                      static_cast<double>(rotation.y) * rotation.y + static_cast<double>(rotation.z) * rotation.z;
        const float  inverse_length = static_cast<float>(1.0 / std::sqrt(length_squared));
        return glm::quat{
            rotation.w * inverse_length,
            rotation.x * inverse_length,
            rotation.y * inverse_length,
            rotation.z * inverse_length,
        };
    }

    auto try_world_to_local(const glm::dvec3& world_position, glm::vec3& out_local_position) const noexcept -> bool {
        if (!wz_finite(world_position) || !wz_finite(m_world_origin))
            return false;
        const glm::dvec3 precise_local = world_position - m_world_origin;
        if (!wz_bullet_representable(precise_local))
            return false;
        out_local_position = glm::vec3{precise_local};
        return wz_finite(out_local_position);
    }

    auto local_to_world_unchecked(const glm::vec3& local_position) const noexcept -> glm::dvec3 {
        return m_world_origin + glm::dvec3{local_position};
    }

    static auto wz_aabbs_overlap(const btVector3& a_min,
                                 const btVector3& a_max,
                                 const btVector3& b_min,
                                 const btVector3& b_max) noexcept -> bool {
        return a_min.x() <= b_max.x() && a_max.x() >= b_min.x() && a_min.y() <= b_max.y() && a_max.y() >= b_min.y() &&
               a_min.z() <= b_max.z() && a_max.z() >= b_min.z();
    }

    auto wake_dynamic_bodies_overlapping(const btVector3& affected_min, const btVector3& affected_max) noexcept -> void {
        for (rigid_body_entry& entry : m_bodies.items()) {
            if (!entry.body || entry.body->getInvMass() == btScalar{0.0})
                continue;
            btVector3 body_min;
            btVector3 body_max;
            entry.body->getAabb(body_min, body_max);
            if (wz_aabbs_overlap(affected_min, affected_max, body_min, body_max))
                entry.body->activate(true);
        }
    }

    auto install_static_triangle_mesh_collision(prepared_static_triangle_mesh_collision prepared)
        -> std::unique_ptr<static_triangle_mesh_collision_resource> {
        if (!prepared.m_storage || !prepared.m_storage->shape)
            return {};

        glm::vec3 local_position;
        if (!try_world_to_local(prepared.m_storage->world_position, local_position))
            return {};
        const glm::quat&  rotation = prepared.m_storage->rotation;
        const btTransform transform{
            btQuaternion{rotation.x, rotation.y, rotation.z, rotation.w},
            btVector3{local_position.x, local_position.y, local_position.z},
        };

        auto resource      = std::make_unique<static_triangle_mesh_collision_resource>();
        resource->prepared = std::move(prepared);
        const btRigidBody::btRigidBodyConstructionInfo construction_info{
            btScalar{0.0},
            nullptr,
            resource->prepared.m_storage->shape.get(),
            btVector3{0.0, 0.0, 0.0},
        };
        resource->body = std::make_unique<btRigidBody>(construction_info);
        resource->body->setWorldTransform(transform);
        resource->body->setInterpolationWorldTransform(transform);

        btVector3 aabb_min;
        btVector3 aabb_max;
        resource->body->getAabb(aabb_min, aabb_max);
        if (!wz_finite(aabb_min) || !wz_finite(aabb_max))
            return {};
        return resource;
    }

    std::unique_ptr<btDefaultCollisionConfiguration>     m_collision_config;
    std::unique_ptr<btCollisionDispatcher>               m_dispatcher;
    std::unique_ptr<btDbvtBroadphase>                    m_broadphase;
    std::unique_ptr<btSequentialImpulseConstraintSolver> m_solver;
    std::unique_ptr<btDiscreteDynamicsWorld>             m_world;
    object_pool<rigid_body_entry, handle_rigid_body>     m_bodies;
    object_pool<static_triangle_mesh_collision_entry, handle_static_triangle_mesh_collision>
               m_static_triangle_mesh_collisions;
    glm::dvec3 m_world_origin{0.0};
};
