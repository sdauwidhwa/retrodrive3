#pragma once

#include "core/handle_pool.hpp"
#include <Jolt/Core/JobSystemSingleThreaded.h>
#include <Jolt/Physics/Body/BodyFilter.h>
#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/ContactListener.h>
#include <Jolt/Physics/Collision/GroupFilter.h>
#include <Jolt/Physics/Collision/GroupFilterTable.h>
#include <Jolt/Physics/Collision/NarrowPhaseQuery.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Constraints/HingeConstraint.h>



// The Jolt headers don't include Jolt.h themselves; it must come before any other Jolt header.


// One-time, process-lifetime Jolt setup (allocator hook, Factory, type registration). Every entry
// point that can construct a Jolt object without going through physics_world::initialize() first
// (the free shape-making functions below, and the static prepare_static_*_collision functions)
// must call this before touching Jolt. Being an ordinary inline function (not inside an anonymous
// namespace) is what makes its function-local static shared across every translation unit that
// includes this header, rather than each TU racing to register Jolt a second time.
inline auto ensure_jolt_initialized() -> void {
    static std::once_flag once;
    std::call_once(once, [] {
        JPH::RegisterDefaultAllocator();
        JPH::Factory::sInstance = new JPH::Factory();
        JPH::RegisterTypes();
    });
}

// Only two object layers exist: everything that never moves under simulation (static colliders,
// mass == 0 rigid bodies) and everything that does (mass > 0 rigid bodies). Each gets its own
// broadphase tree so static colliders never need revisiting by a moving-object
// broadphase update — the standard Jolt setup, see JoltPhysics/HelloWorld/HelloWorld.cpp.
namespace physics_layers {
inline constexpr JPH::ObjectLayer non_moving = 0;
inline constexpr JPH::ObjectLayer moving     = 1;
} // namespace physics_layers

namespace physics_broad_phase_layers {
inline constexpr JPH::BroadPhaseLayer non_moving{0};
inline constexpr JPH::BroadPhaseLayer moving{1};
inline constexpr JPH::uint            count{2};
} // namespace physics_broad_phase_layers

class physics_broad_phase_layer_interface final : public JPH::BroadPhaseLayerInterface {
public:
    auto GetNumBroadPhaseLayers() const -> JPH::uint override {
        return physics_broad_phase_layers::count;
    }

    auto GetBroadPhaseLayer(JPH::ObjectLayer layer) const -> JPH::BroadPhaseLayer override {
        return layer == physics_layers::moving ? physics_broad_phase_layers::moving : physics_broad_phase_layers::non_moving;
    }

#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
    auto GetBroadPhaseLayerName(JPH::BroadPhaseLayer layer) const -> const char* override {
        return layer == physics_broad_phase_layers::moving ? "moving" : "non_moving";
    }
#endif
};

// Non-moving only collides with moving (static-vs-static never needs testing); moving collides
// with everything.
class physics_object_vs_broad_phase_layer_filter final : public JPH::ObjectVsBroadPhaseLayerFilter {
public:
    auto ShouldCollide(JPH::ObjectLayer layer, JPH::BroadPhaseLayer broad_phase_layer) const -> bool override {
        return layer == physics_layers::moving || broad_phase_layer == physics_broad_phase_layers::moving;
    }
};

class physics_object_layer_pair_filter final : public JPH::ObjectLayerPairFilter {
public:
    auto ShouldCollide(JPH::ObjectLayer first, JPH::ObjectLayer second) const -> bool override {
        return first == physics_layers::moving || second == physics_layers::moving;
    }
};

struct tag_rigid_body {};
using handle_rigid_body = compact_handle<tag_rigid_body>;
struct tag_hinge {};
using handle_hinge = compact_handle<tag_hinge>;

// Skips one body, and bodies its collision group refuses.
class physics_body_and_group_filter final : public JPH::BodyFilter {
public:
    physics_body_and_group_filter(JPH::BodyID ignore, JPH::CollisionGroup group)
        : m_ignore(ignore)
        , m_group(std::move(group)) {}
    auto ShouldCollide(const JPH::BodyID& body) const -> bool override { return body != m_ignore; }
    auto ShouldCollideLocked(const JPH::Body& body) const -> bool override { return m_group.CanCollide(body.GetCollisionGroup()); }

private:
    JPH::BodyID         m_ignore;
    JPH::CollisionGroup m_group;
};

struct tag_static_collision {};
using handle_static_collision = compact_handle<tag_static_collision>;

// Static meshes use local float vertices but an absolute double-precision placement. The
// spans are consumed synchronously: physics_world copies both arrays before this call returns, so
// meshing-job output can be released immediately afterwards.
struct static_triangle_mesh_collision_desc {
    std::span<const glm::vec3>     vertices;
    std::span<const std::uint32_t> indices;
    glm::dvec3                     world_position{0.0};
    glm::quat                      rotation{1.0f, 0.0f, 0.0f, 0.0f};
};

class physics_world;

// The expensive, world-independent half of a static collider (triangle mesh, box or cylinder) and its
// placement. A mesh shape copies its input into its own BVH storage, so every prepared shape is
// self-contained. It stays move-only so a prepared collider is installed exactly once. Preparing one
// does not touch a JPH::PhysicsSystem and may therefore run on a worker thread; move it into
// physics_world only for the short install/replacement phase on the physics thread.
class prepared_static_collision {
public:
    prepared_static_collision()  = default;
    ~prepared_static_collision() = default;

    prepared_static_collision(const prepared_static_collision&) = delete;
    auto operator=(const prepared_static_collision&)
        -> prepared_static_collision&                               = delete;
    prepared_static_collision(prepared_static_collision&&) noexcept = default;
    auto operator=(prepared_static_collision&&) noexcept
        -> prepared_static_collision& = default;

    explicit operator bool() const noexcept {
        return static_cast<bool>(m_storage);
    }

private:
    friend class physics_world;

    struct storage {
        glm::dvec3                world_position{0.0};
        glm::quat                 rotation{1.0f, 0.0f, 0.0f, 0.0f};
        JPH::RefConst<JPH::Shape> shape;
    };

    std::unique_ptr<storage> m_storage;
};

// Ref-counted like every Jolt shape: the returned handle keeps the shape alive on its own, and any
// body created against it takes its own reference in turn, so (unlike Bullet's non-owning
// btCollisionShape*) the caller does not need to outlive the bodies using it. Still normally kept
// around and shared across many bodies (e.g. every spawned cylinder in the stress test shares one
// shape) simply to avoid rebuilding it repeatedly.
inline auto make_cylinder_shape(float radius, float half_length) -> JPH::RefConst<JPH::Shape> {
    ensure_jolt_initialized();
    return JPH::RefConst<JPH::Shape>(new JPH::CylinderShape(half_length, radius));
}

// plane_constant matches Bullet's btStaticPlaneShape convention (a point x is solid when
// dot(normal, x) <= plane_constant, i.e. plane_constant is the plane's signed distance from the
// origin along normal). Jolt's JPH::Plane instead stores the negated constant (solid when
// dot(normal, x) + constant <= 0), hence the sign flip below.
inline auto make_static_plane_shape(glm::vec3 normal, float plane_constant) -> JPH::RefConst<JPH::Shape> {
    ensure_jolt_initialized();
    return JPH::RefConst<JPH::Shape>(new JPH::PlaneShape(JPH::Plane(JPH::Vec3(normal.x, normal.y, normal.z), -plane_constant)));
}

// Thin wrapper around a Jolt JPH::PhysicsSystem. Jolt coordinates are deliberately local floats
// (JPH_DOUBLE_PRECISION is off). The local frame moves: m_world_origin is its absolute
// double-precision position and m_origin_velocity its velocity, so Jolt positions and velocities are
// relative to a frame travelling with the bodies. A uniformly moving frame is inertial, so advancing
// it each step changes no outcome. All mutation is synchronous and must happen on the physics
// thread, outside step(). Applies zero gravity; callers apply gravity as velocity changes.
class physics_world {
public:
    static constexpr float k_max_linear_velocity = 3000.0f; // Relative to the frame.

    // World-space motion of a body; linear_velocity is absolute, at the center of mass.
    struct rigid_body_motion {
        glm::dvec3 center_of_mass{0.0};
        glm::dvec3 linear_velocity{0.0};
        glm::vec3  angular_velocity{0.0f};
        float      inverse_mass{};
        glm::mat3  inverse_inertia{0.0f};
    };

    struct ray_hit {
        float             fraction{};
        glm::vec3         normal{0.0f};
        handle_rigid_body body; // Invalid for static colliders.
    };

    struct rigid_body_transform {
        glm::vec3 position{0.0f};
        glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
    };

    struct rigid_body_world_transform {
        glm::dvec3 position{0.0};
        glm::quat  rotation{1.0f, 0.0f, 0.0f, 0.0f};
    };

    // A contact that began in a step with its bodies approaching at least at the impact floor.
    struct contact_impact {
        handle_rigid_body first, second;                 // Invalid for static colliders.
        glm::vec3         first_point{}, second_point{}; // In each body's own frame.
        float             speed{};                       // Along the contact normal.
    };

    physics_world() = default;
    ~physics_world() {
        reset();
    }

    physics_world(const physics_world&)                    = delete;
    auto operator=(const physics_world&) -> physics_world& = delete;
    physics_world(physics_world&&)                         = delete;
    auto operator=(physics_world&&) -> physics_world&      = delete;

    // world_origin is the absolute coordinate represented by Jolt's local origin and defaults to
    // zero. False rejects invalid input without disturbing an already-initialized world.
    // A compact world holds a few hundred bodies.
    auto initialize(glm::dvec3 world_origin = glm::dvec3{0.0}, bool wz_compact = false) -> bool {
        if (!wz_finite(world_origin))
            return false;

        reset();
        ensure_jolt_initialized();
        m_world_origin = world_origin;

        // Bodies/pairs/contacts sized generously for static-collider churn plus a modest number
        // of dynamic bodies; see JoltPhysics/HelloWorld/HelloWorld.cpp for the "real project"
        // guidance these follow.
        const JPH::uint     max_bodies              = wz_compact ? 1024 : 65536;
        constexpr JPH::uint num_body_mutexes        = 0; // 0 selects Jolt's own default
        const JPH::uint     max_body_pairs          = wz_compact ? 4096 : 65536;
        const JPH::uint     max_contact_constraints = wz_compact ? 1024 : 10240;

        m_temp_allocator = std::make_unique<JPH::TempAllocatorImpl>((wz_compact ? 4 : 10) * 1024 * 1024);
        m_job_system     = std::make_unique<JPH::JobSystemSingleThreaded>(JPH::cMaxPhysicsJobs);

        m_broad_phase_layer_interface  = std::make_unique<physics_broad_phase_layer_interface>();
        m_object_vs_broad_phase_filter = std::make_unique<physics_object_vs_broad_phase_layer_filter>();
        m_object_layer_pair_filter     = std::make_unique<physics_object_layer_pair_filter>();

        m_physics_system = std::make_unique<JPH::PhysicsSystem>();
        m_physics_system->Init(
            max_bodies,
            num_body_mutexes,
            max_body_pairs,
            max_contact_constraints,
            *m_broad_phase_layer_interface,
            *m_object_vs_broad_phase_filter,
            *m_object_layer_pair_filter);
        m_physics_system->SetGravity(JPH::Vec3::sZero());
        m_physics_system->SetContactListener(&m_contact_listener);
        m_body_interface = &m_physics_system->GetBodyInterface();
        return true;
    }

    // Zero, the default, keeps no impacts.
    auto set_impact_floor(float speed) -> void { m_contact_listener.floor = speed; }
    // Since the last call, in the order the steps found them.
    auto take_impacts() -> std::vector<contact_impact> {
        std::vector<contact_impact> out;
        const auto                  handle_of = [&](JPH::BodyID id, JPH::uint64 data) {
            const handle_rigid_body candidate{.index = static_cast<std::uint32_t>(data >> 32), .generation = static_cast<std::uint32_t>(data)};
            const auto*             entry = m_bodies.get(candidate);
            return entry && entry->id == id ? candidate : handle_rigid_body{};
        };
        for (const auto& found : m_contact_listener.v_found)
            out.push_back({handle_of(found.first, found.first_data), handle_of(found.second, found.second_data), found.first_point, found.second_point, found.speed});
        m_contact_listener.v_found.clear();
        return out;
    }

    auto world_origin() const noexcept -> const glm::dvec3& {
        return m_world_origin;
    }

    auto set_gravity(glm::vec3 gravity) -> void {
        if (m_physics_system)
            m_physics_system->SetGravity(to_jolt(gravity));
    }

    auto origin_velocity() const noexcept -> const glm::dvec3& {
        return m_origin_velocity;
    }

    // Changes the frame's velocity while keeping every body's absolute velocity. A static body
    // cannot follow a moving frame, so a world holding one keeps a frame at rest.
    auto set_origin_velocity(const glm::dvec3& velocity) -> bool {
        if (!wz_finite(velocity))
            return false;
        if (velocity == m_origin_velocity)
            return true;
        if (!m_static_collisions.items().empty() || std::ranges::any_of(m_bodies.items(), [](const auto& entry) { return !entry.dynamic; }))
            return false;
        const JPH::Vec3 shift = to_jolt(m_origin_velocity - velocity);
        for (const rigid_body_entry& entry : m_bodies.items())
            m_body_interface->SetLinearVelocity(entry.id, m_body_interface->GetLinearVelocity(entry.id) + shift);
        m_origin_velocity = velocity;
        return true;
    }

    auto world_to_local(const glm::dvec3& world_position) const -> glm::vec3 {
        glm::vec3 local_position;
        if (!try_world_to_local(world_position, local_position))
            throw std::invalid_argument("world position is non-finite or not representable by Jolt");
        return local_position;
    }

    auto local_to_world(const glm::vec3& local_position) const -> glm::dvec3 {
        if (!wz_finite(local_position))
            throw std::invalid_argument("local Jolt position is non-finite");
        const glm::dvec3 world_position = m_world_origin + glm::dvec3{local_position};
        if (!wz_finite(world_position))
            throw std::overflow_error("local-to-world position conversion overflowed");
        return world_position;
    }

    // Uniformly translates every Jolt body so its absolute world position remains unchanged.
    // Velocities and constraint-local frames are unchanged.
    auto rebase_world_origin(const glm::dvec3& new_world_origin) -> bool {
        if (!wz_finite(new_world_origin))
            return false;
        if (new_world_origin == m_world_origin)
            return true;
        if (!m_physics_system) {
            m_world_origin = new_world_origin;
            return true;
        }

        const glm::dvec3 precise_local_shift = m_world_origin - new_world_origin;
        if (!wz_representable(precise_local_shift))
            return false;

        JPH::BodyIDVector body_ids;
        m_physics_system->GetBodies(body_ids);

        // Validate the complete operation before moving any object, keeping rejection atomic. An
        // individually representable shift can still overflow an already-large local transform or
        // AABB when the two are added.
        for (const JPH::BodyID& id : body_ids) {
            JPH::RVec3 position;
            JPH::Quat  rotation;
            m_body_interface->GetPositionAndRotation(id, position, rotation);
            const JPH::AABox bounds = m_body_interface->GetShape(id)->GetWorldSpaceBounds(
                JPH::Mat44::sRotationTranslation(rotation, position),
                JPH::Vec3::sOne());
            if (!wz_representable(to_double(position) + precise_local_shift) ||
                !wz_representable(to_double(bounds.mMin) + precise_local_shift) ||
                !wz_representable(to_double(bounds.mMax) + precise_local_shift))
                return false;
        }

        const JPH::Vec3 local_shift = to_jolt(precise_local_shift);
        for (const JPH::BodyID& id : body_ids) {
            JPH::RVec3 position;
            JPH::Quat  rotation;
            m_body_interface->GetPositionAndRotation(id, position, rotation);
            m_body_interface->SetPositionAndRotation(id, position + local_shift, rotation, JPH::EActivation::DontActivate);
        }

        m_world_origin = new_world_origin;
        return true;
    }

    // The caller (gameplay_tick's fixed-timestep accumulator, see app.cpp) passes one gameplay
    // tick. Supplying dt as the delta time with a single collision step guarantees exactly one
    // simulation step of that size rather than accidentally falling back to some other rate.
    auto step(float dt) -> void {
        if (!m_physics_system || !std::isfinite(dt) || dt <= 0.0f)
            return;
        m_physics_system->Update(dt, 1, m_temp_allocator.get(), m_job_system.get());
        m_world_origin += m_origin_velocity * static_cast<double>(dt);
    }

    // shape is non-owning to store beyond this call (see make_*_shape above: Jolt shapes are
    // ref-counted and the created body takes its own reference). mass == 0 creates a static body
    // (infinite mass, never moved by the simulation). linear_velocity seeds the body's initial
    // velocity (e.g. a thrown/launched object) — plain kinematics, unrelated to the gravity API
    // removed above.
    auto create_rigid_body(const JPH::Shape* shape,
                           float             mass,
                           const glm::vec3&  position,
                           const glm::quat&  rotation,
                           const glm::vec3&  linear_velocity    = glm::vec3{0.0f},
                           bool              wz_rotation_locked = false,
                           float             friction           = 0.2f) -> handle_rigid_body {
        if (!m_physics_system || !shape || !std::isfinite(mass) || mass < 0.0f || !wz_finite(position) || !wz_valid_rotation(rotation) ||
            !wz_finite(linear_velocity))
            return {};
        if (!wz_finite(local_to_world_unchecked(position)))
            return {};

        // JPH::Quat is (x,y,z,w); glm::quat is (w,x,y,z) — easy to transpose by accident.
        const glm::quat normalized_rotation = normalize_rotation(rotation);
        const JPH::Vec3 jolt_position{position.x, position.y, position.z};
        const JPH::Quat jolt_rotation{normalized_rotation.x, normalized_rotation.y, normalized_rotation.z, normalized_rotation.w};

        const JPH::AABox bounds =
            shape->GetWorldSpaceBounds(JPH::Mat44::sRotationTranslation(jolt_rotation, jolt_position), JPH::Vec3::sOne());
        if (!wz_finite(bounds.mMin) || !wz_finite(bounds.mMax))
            return {};

        const bool                wz_dynamic = mass > 0.0f;
        JPH::BodyCreationSettings settings(
            shape,
            jolt_position,
            jolt_rotation,
            wz_dynamic ? JPH::EMotionType::Dynamic : JPH::EMotionType::Static,
            wz_dynamic ? physics_layers::moving : physics_layers::non_moving);
        if (wz_dynamic) {
            settings.mMotionQuality                = JPH::EMotionQuality::LinearCast;
            settings.mOverrideMassProperties       = JPH::EOverrideMassProperties::CalculateInertia;
            settings.mMassPropertiesOverride.mMass = mass;
            settings.mMaxLinearVelocity            = k_max_linear_velocity;
            if (wz_rotation_locked)
                settings.mAllowedDOFs = JPH::EAllowedDOFs::TranslationX | JPH::EAllowedDOFs::TranslationY | JPH::EAllowedDOFs::TranslationZ;
        }
        settings.mFriction       = friction;
        settings.mLinearVelocity = JPH::Vec3(linear_velocity.x, linear_velocity.y, linear_velocity.z);
        settings.mLinearDamping  = 0;
        settings.mAngularDamping = 0;

        JPH::Body* body = m_body_interface->CreateBody(settings);
        if (!body)
            return {};

        const handle_rigid_body handle = m_bodies.create({.id = body->GetID(), .dynamic = wz_dynamic});
        body->SetUserData((static_cast<JPH::uint64>(handle.index) << 32) | handle.generation);
        m_body_interface->AddBody(body->GetID(), wz_dynamic ? JPH::EActivation::Activate : JPH::EActivation::DontActivate);
        return handle;
    }

    auto create_rigid_body_world(const JPH::Shape* shape,
                                 float             mass,
                                 const glm::dvec3& world_position,
                                 const glm::quat&  rotation,
                                 const glm::vec3&  linear_velocity    = glm::vec3{0.0f},
                                 bool              wz_rotation_locked = false,
                                 float             friction           = 0.2f) -> handle_rigid_body {
        glm::vec3 local_position;
        if (!try_world_to_local(world_position, local_position))
            return {};
        return create_rigid_body(shape, mass, local_position, rotation, glm::vec3{glm::dvec3{linear_velocity} - m_origin_velocity}, wz_rotation_locked, friction);
    }

    // World-space force and torque that apply_local_force would add, for callers that must know
    // the accelerations they cause.
    auto local_force_and_torque(handle_rigid_body handle, glm::vec3 force, glm::vec3 application_point) const -> std::pair<glm::vec3, glm::vec3> {
        const auto* entry = m_bodies.get(handle);
        if (!entry || !entry->dynamic)
            return {};
        const auto      rotation = m_body_interface->GetRotation(entry->id);
        const auto      arm      = JPH::Vec3(application_point.x, application_point.y, application_point.z) - m_body_interface->GetShape(entry->id)->GetCenterOfMass();
        const JPH::Vec3 local_force{force.x, force.y, force.z};
        return {to_glm(rotation * local_force), to_glm(rotation * arm.Cross(local_force))};
    }

    auto add_force_and_torque(handle_rigid_body handle, glm::vec3 force, glm::vec3 torque) -> void {
        if (const auto* entry = m_bodies.get(handle); entry && entry->dynamic)
            m_body_interface->AddForceAndTorque(entry->id, to_jolt(force), to_jolt(torque));
    }

    // Velocity changes are frame independent, so callers pass absolute deltas.
    auto add_velocity(handle_rigid_body handle, glm::vec3 linear, glm::vec3 angular) -> void {
        if (const auto* entry = m_bodies.get(handle); entry && entry->dynamic) {
            m_body_interface->SetLinearAndAngularVelocity(entry->id, m_body_interface->GetLinearVelocity(entry->id) + to_jolt(linear), m_body_interface->GetAngularVelocity(entry->id) + to_jolt(angular));
            m_body_interface->ActivateBody(entry->id);
        }
    }

    auto set_rotation(handle_rigid_body handle, glm::quat rotation) -> void {
        if (const auto* entry = m_bodies.get(handle); entry && wz_valid_rotation(rotation)) {
            const auto q = normalize_rotation(rotation);
            m_body_interface->SetRotation(entry->id, JPH::Quat{q.x, q.y, q.z, q.w}, JPH::EActivation::DontActivate);
        }
    }

    auto motion(handle_rigid_body handle) const -> rigid_body_motion {
        const auto* entry = m_bodies.get(handle);
        if (!entry || !m_physics_system)
            return {};
        JPH::BodyLockRead lock(m_physics_system->GetBodyLockInterface(), entry->id);
        if (!lock.Succeeded())
            return {};
        const JPH::Body&  body = lock.GetBody();
        rigid_body_motion out{
            .center_of_mass   = local_to_world_unchecked(to_glm(body.GetCenterOfMassPosition())),
            .linear_velocity  = m_origin_velocity + glm::dvec3{to_glm(body.GetLinearVelocity())},
            .angular_velocity = to_glm(body.GetAngularVelocity()),
        };
        if (const auto* properties = body.GetMotionPropertiesUnchecked(); properties && entry->dynamic) {
            out.inverse_mass         = properties->GetInverseMass();
            const JPH::Mat44 inertia = body.GetInverseInertia();
            for (int c = 0; c < 3; ++c)
                out.inverse_inertia[c] = to_glm(inertia.GetColumn3(c));
        }
        return out;
    }

    // Closest hit of a segment from world_origin along direction (its length is the range).
    auto cast_ray(const glm::dvec3& world_origin, glm::vec3 direction, handle_rigid_body ignore = {}) const -> std::optional<ray_hit> {
        glm::vec3 origin;
        if (!m_physics_system || !try_world_to_local(world_origin, origin))
            return std::nullopt;
        const JPH::RRayCast           ray{to_jolt(origin), to_jolt(direction)};
        JPH::RayCastResult            result;
        const auto*                   ignored = m_bodies.get(ignore);
        physics_body_and_group_filter filter(ignored ? ignored->id : JPH::BodyID{}, ignored ? m_body_interface->GetCollisionGroup(ignored->id) : JPH::CollisionGroup{});
        if (!m_physics_system->GetNarrowPhaseQuery().CastRay(ray, result, {}, {}, filter))
            return std::nullopt;
        ray_hit           hit{.fraction = result.mFraction};
        JPH::BodyLockRead lock(m_physics_system->GetBodyLockInterface(), result.mBodyID);
        if (lock.Succeeded()) {
            const JPH::Body& body        = lock.GetBody();
            hit.normal                   = to_glm(body.GetWorldSpaceSurfaceNormal(result.mSubShapeID2, ray.GetPointOnRay(result.mFraction)));
            const auto              data = body.GetUserData();
            const handle_rigid_body candidate{.index = static_cast<std::uint32_t>(data >> 32), .generation = static_cast<std::uint32_t>(data)};
            if (const auto* entry = m_bodies.get(candidate); entry && entry->id == result.mBodyID)
                hit.body = candidate;
        }
        return hit;
    }

    // Bodies within margin of this body's shape where it is now that it may collide with, terrain
    // excluded.
    auto touching(handle_rigid_body handle, float margin) const -> std::vector<handle_rigid_body> {
        std::vector<handle_rigid_body> out;
        const auto*                    entry = m_bodies.get(handle);
        if (!m_physics_system || !entry)
            return out;
        JPH::RefConst<JPH::Shape> shape;
        JPH::RMat44               transform;
        JPH::CollisionGroup       group;
        {
            JPH::BodyLockRead lock(m_physics_system->GetBodyLockInterface(), entry->id);
            if (!lock.Succeeded())
                return out;
            shape     = lock.GetBody().GetShape();
            transform = lock.GetBody().GetCenterOfMassTransform();
            group     = lock.GetBody().GetCollisionGroup();
        }
        JPH::CollideShapeSettings settings;
        settings.mMaxSeparationDistance = margin;
        JPH::AllHitCollisionCollector<JPH::CollideShapeCollector> collector;
        physics_body_and_group_filter                             filter(entry->id, group);
        m_physics_system->GetNarrowPhaseQuery().CollideShape(shape, JPH::Vec3::sOne(), transform, settings, JPH::RVec3::sZero(), collector, {}, {}, filter);
        for (const auto& hit : collector.mHits) {
            JPH::BodyLockRead other(m_physics_system->GetBodyLockInterface(), hit.mBodyID2);
            if (!other.Succeeded())
                continue;
            const auto              data = other.GetBody().GetUserData();
            const handle_rigid_body candidate{.index = static_cast<std::uint32_t>(data >> 32), .generation = static_cast<std::uint32_t>(data)};
            if (const auto* found = m_bodies.get(candidate); found && found->id == hit.mBodyID2 && std::ranges::find(out, candidate) == out.end())
                out.push_back(candidate);
        }
        return out;
    }

    // Whether the body is within margin of a static collider.
    auto wz_touching_static(handle_rigid_body handle, float margin) const -> bool {
        const auto* entry = m_bodies.get(handle);
        if (!m_physics_system || !entry)
            return false;
        JPH::RefConst<JPH::Shape> shape;
        JPH::RMat44               transform;
        {
            JPH::BodyLockRead lock(m_physics_system->GetBodyLockInterface(), entry->id);
            if (!lock.Succeeded())
                return false;
            shape     = lock.GetBody().GetShape();
            transform = lock.GetBody().GetCenterOfMassTransform();
        }
        JPH::CollideShapeSettings settings;
        settings.mMaxSeparationDistance = margin;
        JPH::AnyHitCollisionCollector<JPH::CollideShapeCollector> collector;
        m_physics_system->GetNarrowPhaseQuery().CollideShape(shape, JPH::Vec3::sOne(), transform, settings, JPH::RVec3::sZero(), collector, JPH::SpecifiedBroadPhaseLayerFilter{physics_broad_phase_layers::non_moving}, JPH::SpecifiedObjectLayerFilter{physics_layers::non_moving});
        return collector.HadHit();
    }

    // Whether a shape placed here would touch any body, terrain included.
    auto wz_overlaps(const JPH::Shape* shape, const glm::dvec3& world_position, glm::quat rotation) const -> bool {
        glm::vec3 position;
        if (!m_physics_system || !try_world_to_local(world_position, position))
            return false;
        JPH::AnyHitCollisionCollector<JPH::CollideShapeCollector> collector;
        const auto                                                transform = JPH::RMat44::sRotationTranslation(JPH::Quat{rotation.x, rotation.y, rotation.z, rotation.w}, to_jolt(position));
        m_physics_system->GetNarrowPhaseQuery().CollideShape(shape, JPH::Vec3::sOne(), transform, {}, JPH::RVec3::sZero(), collector);
        return collector.HadHit();
    }

    // Immediate, unlike render_scene::destroy() — a physics body has no in-flight-GPU-style hazard
    // requiring a deferred flush here.
    auto apply_local_force(handle_rigid_body handle, glm::vec3 force, glm::vec3 application_point) -> void {
        if (const auto* entry = m_bodies.get(handle); entry && entry->dynamic) {
            // Compute the moment arm in body space so a distant world origin cannot introduce
            // spurious torque when the thrust line passes through the center of mass.
            const auto      rotation = m_body_interface->GetRotation(entry->id);
            const auto      arm      = JPH::Vec3(application_point.x, application_point.y, application_point.z) - m_body_interface->GetShape(entry->id)->GetCenterOfMass();
            const JPH::Vec3 local_force{force.x, force.y, force.z};
            m_body_interface->AddForceAndTorque(entry->id, rotation * local_force, rotation * arm.Cross(local_force));
        }
    }

    // Contacts and queries skip pairs the group's filter refuses. The filter must outlive the body.
    auto set_collision_group(handle_rigid_body handle, const JPH::GroupFilter* filter, std::uint32_t group, std::uint32_t sub_group) -> void {
        if (const auto* entry = m_bodies.get(handle))
            m_body_interface->SetCollisionGroup(entry->id, JPH::CollisionGroup(filter, group, sub_group));
    }

    // Bodies of one set collide with each other except for the listed pairs, given by index.
    auto exclude_collisions(std::span<const handle_rigid_body> bodies, std::span<const std::pair<uint32_t, uint32_t>> pairs) -> void {
        JPH::Ref<JPH::GroupFilterTable> filter = new JPH::GroupFilterTable(static_cast<JPH::uint>(bodies.size()));
        for (const auto [a, b] : pairs)
            filter->DisableCollision(a, b);
        const auto group = ++m_last_collision_group;
        for (uint32_t i = 0; i < bodies.size(); ++i)
            set_collision_group(bodies[i], filter, group, i);
    }

    // Joins two bodies whose origin frames share coordinates, such as bodies of one vessel as
    // built: point, axis and normal are in those coordinates, with the normal across the axis.
    // Angles are in radians, zero where the bodies lay as built. A motor of limited torque turns
    // the second body toward the target.
    auto create_hinge(handle_rigid_body first, handle_rigid_body second, glm::vec3 point, glm::vec3 axis, glm::vec3 normal, float minimum, float maximum, float motor_torque) -> handle_hinge {
        const auto* p_first  = m_bodies.get(first);
        const auto* p_second = m_bodies.get(second);
        if (!p_first || !p_second || !m_physics_system)
            return {};
        const auto                   first_center  = m_body_interface->GetShape(p_first->id)->GetCenterOfMass();
        const auto                   second_center = m_body_interface->GetShape(p_second->id)->GetCenterOfMass();
        JPH::HingeConstraintSettings settings;
        settings.mSpace      = JPH::EConstraintSpace::LocalToBodyCOM;
        settings.mPoint1     = to_jolt(point) - first_center;
        settings.mPoint2     = to_jolt(point) - second_center;
        settings.mHingeAxis1 = settings.mHingeAxis2 = to_jolt(axis);
        settings.mNormalAxis1 = settings.mNormalAxis2 = to_jolt(normal);
        settings.mLimitsMin                           = minimum;
        settings.mLimitsMax                           = maximum;
        settings.mMotorSettings                       = JPH::MotorSettings(2.0f, 1.0f);
        settings.mMotorSettings.SetTorqueLimit(motor_torque);
        auto* p_constraint = static_cast<JPH::HingeConstraint*>(m_body_interface->CreateConstraint(&settings, p_first->id, p_second->id));
        if (!p_constraint)
            return {};
        p_constraint->SetMotorState(JPH::EMotorState::Position);
        m_physics_system->AddConstraint(p_constraint);
        return m_hinges.create({.constraint = p_constraint});
    }
    auto set_hinge_target(handle_hinge handle, float angle) -> void {
        if (auto* entry = m_hinges.get(handle)) {
            entry->constraint->SetTargetAngle(angle);
            m_body_interface->ActivateConstraint(entry->constraint.GetPtr());
        }
    }
    auto hinge_angle(handle_hinge handle) const -> float {
        const auto* entry = m_hinges.get(handle);
        return entry ? entry->constraint->GetCurrentAngle() : 0.0f;
    }
    auto destroy(handle_hinge handle) noexcept -> void {
        if (auto* entry = m_hinges.get(handle); entry && m_physics_system)
            m_physics_system->RemoveConstraint(entry->constraint.GetPtr());
        m_hinges.destroy(handle);
    }

    // What create_rigid_body needs to make another body like this one, in any world.
    struct rigid_body_copy {
        JPH::RefConst<JPH::Shape> shape;
        float                     mass{};
        bool                      wz_rotation_locked{};
        float                     friction{};
    };
    auto copy_of(handle_rigid_body handle) const -> rigid_body_copy {
        const auto* entry = m_bodies.get(handle);
        if (!entry || !m_physics_system)
            return {};
        JPH::BodyLockRead lock(m_physics_system->GetBodyLockInterface(), entry->id);
        if (!lock.Succeeded())
            return {};
        const JPH::Body& body = lock.GetBody();
        rigid_body_copy  out{.shape = body.GetShape(), .friction = body.GetFriction()};
        if (const auto* properties = body.GetMotionPropertiesUnchecked(); properties && entry->dynamic) {
            out.mass               = 1.0f / properties->GetInverseMass();
            out.wz_rotation_locked = properties->GetAllowedDOFs() == (JPH::EAllowedDOFs::TranslationX | JPH::EAllowedDOFs::TranslationY | JPH::EAllowedDOFs::TranslationZ);
        }
        return out;
    }

    // Moves a body to a world-space pose (body origin) with an absolute velocity at its center of mass.
    auto set_state(handle_rigid_body handle, const glm::dvec3& world_position, glm::quat rotation, const glm::dvec3& linear_velocity, glm::vec3 angular_velocity) -> void {
        const auto* entry = m_bodies.get(handle);
        glm::vec3   position;
        if (!entry || !entry->dynamic || !try_world_to_local(world_position, position) || !wz_valid_rotation(rotation))
            return;
        const auto q = normalize_rotation(rotation);
        m_body_interface->SetPositionRotationAndVelocity(entry->id, to_jolt(position), JPH::Quat{q.x, q.y, q.z, q.w}, to_jolt(glm::vec3{linear_velocity - m_origin_velocity}), to_jolt(angular_velocity));
        m_body_interface->ActivateBody(entry->id);
    }

    auto activate(handle_rigid_body handle) -> void {
        if (const auto* entry = m_bodies.get(handle); entry && entry->dynamic)
            m_body_interface->ActivateBody(entry->id);
    }

    auto replace_dynamic_shape(handle_rigid_body handle, const JPH::Shape* shape) -> void {
        const auto id         = m_bodies.get(handle)->id;
        const auto old_center = m_body_interface->GetCenterOfMassPosition(id);
        m_body_interface->SetShape(id, shape, true, JPH::EActivation::Activate);
        // Keep the velocity at the construction origin continuous across a COM shift.
        const auto shift = m_body_interface->GetCenterOfMassPosition(id) - old_center;
        m_body_interface->AddLinearVelocity(id, m_body_interface->GetAngularVelocity(id).Cross(shift));
    }

    // Scales mass and inertia together, as if the body's density changed.
    auto set_mass(handle_rigid_body handle, float mass) -> void {
        const auto* entry = m_bodies.get(handle);
        if (!entry || !entry->dynamic || !std::isfinite(mass) || mass <= 0.0f)
            return;
        JPH::BodyLockWrite lock(m_physics_system->GetBodyLockInterface(), entry->id);
        if (!lock.Succeeded())
            return;
        auto*       properties = lock.GetBody().GetMotionProperties();
        const float ratio      = mass * properties->GetInverseMass();
        properties->SetInverseMass(1.0f / mass);
        properties->SetInverseInertia(properties->GetInverseInertiaDiagonal() / ratio, properties->GetInertiaRotation());
    }

    auto set_angular_velocity(handle_rigid_body handle, glm::vec3 velocity) -> void {
        if (const auto* entry = m_bodies.get(handle); entry && entry->dynamic)
            m_body_interface->SetAngularVelocity(entry->id, {velocity.x, velocity.y, velocity.z});
    }
    auto wz_dynamic(handle_rigid_body handle) const -> bool {
        const auto* entry = m_bodies.get(handle);
        return entry && entry->dynamic;
    }

    // Absolute linear velocity of the body origin's center of mass, and angular velocity.
    auto velocities(handle_rigid_body handle) const -> std::pair<glm::vec3, glm::vec3> {
        JPH::Vec3 linear = JPH::Vec3::sZero(), angular = JPH::Vec3::sZero();
        if (const auto* entry = m_bodies.get(handle); entry && m_body_interface)
            m_body_interface->GetLinearAndAngularVelocity(entry->id, linear, angular);
        return {glm::vec3{m_origin_velocity + glm::dvec3{to_glm(linear)}}, to_glm(angular)};
    }

    // Recreates a body in target with the same absolute pose and, if dynamic, the same motion,
    // mass and inertia, converting through double precision, and destroys the original. Contacts
    // are not carried. A static body needs a target frame at rest.
    auto transfer_rigid_body(handle_rigid_body handle, physics_world& target) -> handle_rigid_body {
        const auto* entry = m_bodies.get(handle);
        if (!entry || !m_physics_system || !target.m_physics_system)
            return {};
        if (!entry->dynamic) {
            if (target.m_origin_velocity != glm::dvec3{})
                return {};
            JPH::RefConst<JPH::Shape> shape;
            glm::dvec3                world_position;
            glm::quat                 rotation;
            float                     friction{};
            {
                JPH::BodyLockRead lock(m_physics_system->GetBodyLockInterface(), entry->id);
                if (!lock.Succeeded())
                    return {};
                const JPH::Body& body = lock.GetBody();
                const JPH::Quat  q    = body.GetRotation();
                shape                 = body.GetShape();
                world_position        = local_to_world_unchecked(to_glm(body.GetPosition()));
                rotation              = glm::quat{q.GetW(), q.GetX(), q.GetY(), q.GetZ()};
                friction              = body.GetFriction();
            }
            const auto moved = target.create_rigid_body_world(shape.GetPtr(), 0, world_position, rotation, {}, false, friction);
            if (moved)
                destroy(handle);
            return moved;
        }
        JPH::RefConst<JPH::Shape> shape;
        glm::dvec3                world_position, linear_velocity;
        glm::quat                 rotation;
        glm::vec3                 angular_velocity, inverse_inertia_diagonal;
        JPH::Quat                 inertia_rotation;
        float                     mass{}, friction{};
        bool                      wz_rotation_locked{};
        {
            JPH::BodyLockRead lock(m_physics_system->GetBodyLockInterface(), entry->id);
            if (!lock.Succeeded())
                return {};
            const JPH::Body& body       = lock.GetBody();
            const auto*      properties = body.GetMotionProperties();
            const JPH::Quat  q          = body.GetRotation();
            shape                       = body.GetShape();
            world_position              = local_to_world_unchecked(to_glm(body.GetPosition()));
            rotation                    = glm::quat{q.GetW(), q.GetX(), q.GetY(), q.GetZ()};
            linear_velocity             = m_origin_velocity + glm::dvec3{to_glm(body.GetLinearVelocity())};
            angular_velocity            = to_glm(body.GetAngularVelocity());
            mass                        = 1.0f / properties->GetInverseMass();
            inverse_inertia_diagonal    = to_glm(properties->GetInverseInertiaDiagonal());
            inertia_rotation            = properties->GetInertiaRotation();
            friction                    = body.GetFriction();
            wz_rotation_locked          = properties->GetAllowedDOFs() == (JPH::EAllowedDOFs::TranslationX | JPH::EAllowedDOFs::TranslationY | JPH::EAllowedDOFs::TranslationZ);
        }
        glm::vec3 local_position;
        if (!target.try_world_to_local(world_position, local_position))
            return {};
        const auto moved = target.create_rigid_body(shape.GetPtr(), mass, local_position, rotation, glm::vec3{linear_velocity - target.m_origin_velocity}, wz_rotation_locked, friction);
        if (!moved)
            return {};
        target.set_angular_velocity(moved, angular_velocity);
        {
            JPH::BodyLockWrite lock(target.m_physics_system->GetBodyLockInterface(), target.m_bodies.get(moved)->id);
            if (lock.Succeeded())
                lock.GetBody().GetMotionProperties()->SetInverseInertia(to_jolt(inverse_inertia_diagonal), inertia_rotation);
        }
        destroy(handle);
        return moved;
    }

    auto destroy(handle_rigid_body handle) noexcept -> void {
        if (rigid_body_entry* entry = m_bodies.get(handle); entry && m_body_interface) {
            m_body_interface->RemoveBody(entry->id);
            m_body_interface->DestroyBody(entry->id);
        }
        m_bodies.destroy(handle);
    }

    // Read-only activation state for regression tests and gameplay diagnostics. A dead/static
    // handle reports false.
    auto wz_active(handle_rigid_body handle) const noexcept -> bool {
        const rigid_body_entry* entry = m_bodies.get(handle);
        return entry && entry->dynamic && m_body_interface && m_body_interface->IsActive(entry->id);
    }

    // Copies and validates the source arrays, then builds the expensive Jolt mesh shape without
    // touching this or any other physics system. This function is safe to run on a worker
    // provided each worker owns its input spans for the duration of the call.
    static auto prepare_static_triangle_mesh_collision(const static_triangle_mesh_collision_desc& desc)
        -> prepared_static_collision {
        if (!wz_valid_rotation(desc.rotation))
            return {};
        auto result = prepare_static_collision(make_static_triangle_mesh_shape(desc.vertices, desc.indices), desc.world_position);
        if (result)
            result.m_storage->rotation = normalize_rotation(desc.rotation);
        return result;
    }

    // The mesh shape alone, so one can be shared between worlds. Null when the input is unusable.
    static auto make_static_triangle_mesh_shape(std::span<const glm::vec3> vertices, std::span<const std::uint32_t> indices)
        -> JPH::RefConst<JPH::Shape> {
        if (vertices.empty() || indices.empty() || indices.size() % 3 != 0)
            return {};
        // Jolt's indexed triangles reference vertices with a 32-bit index.
        if (vertices.size() > static_cast<std::size_t>(std::numeric_limits<std::uint32_t>::max()))
            return {};
        for (std::uint32_t index : indices) {
            if (index >= vertices.size())
                return {};
        }

        glm::dvec3 bounds_min{vertices.front()};
        glm::dvec3 bounds_max{vertices.front()};
        for (const glm::vec3& vertex : vertices) {
            if (!wz_finite(vertex))
                return {};
            const glm::dvec3 precise_vertex{vertex};
            bounds_min = glm::min(bounds_min, precise_vertex);
            bounds_max = glm::max(bounds_max, precise_vertex);
        }
        if (!wz_representable(bounds_min) || !wz_representable(bounds_max) || !wz_representable(bounds_max - bounds_min))
            return {};

        ensure_jolt_initialized();

        JPH::VertexList jolt_vertices;
        jolt_vertices.reserve(vertices.size());
        for (const glm::vec3& vertex : vertices)
            jolt_vertices.emplace_back(vertex.x, vertex.y, vertex.z);

        JPH::IndexedTriangleList jolt_triangles;
        jolt_triangles.reserve(indices.size() / 3);
        for (std::size_t index = 0; index < indices.size(); index += 3)
            jolt_triangles.emplace_back(indices[index], indices[index + 1], indices[index + 2]);

        JPH::MeshShapeSettings          mesh_settings(std::move(jolt_vertices), std::move(jolt_triangles));
        JPH::ShapeSettings::ShapeResult mesh_result = mesh_settings.Create();
        if (mesh_result.HasError())
            return {};
        return mesh_result.Get();
    }

    static auto prepare_static_box_collision(glm::vec3 half_extent, glm::dvec3 world_position, glm::quat rotation)
        -> prepared_static_collision {
        if (!wz_valid_rotation(rotation) || !wz_finite(half_extent))
            return {};
        ensure_jolt_initialized();
        auto result = prepare_static_collision(new JPH::BoxShape(JPH::Vec3(half_extent.x, half_extent.y, half_extent.z)), world_position);
        if (result)
            result.m_storage->rotation = normalize_rotation(rotation);
        return result;
    }

    // Its axis runs along the rotation's +Y through world_position, its centre.
    static auto prepare_static_cylinder_collision(float radius, float half_height, glm::dvec3 world_position, glm::quat rotation)
        -> prepared_static_collision {
        if (!wz_valid_rotation(rotation) || !(radius > 0.0f) || !(half_height > 0.0f) || !std::isfinite(radius) || !std::isfinite(half_height))
            return {};
        ensure_jolt_initialized();
        const float convex_radius = std::min({JPH::cDefaultConvexRadius, 0.5f * radius, 0.5f * half_height});
        auto        result        = prepare_static_collision(new JPH::CylinderShape(half_height, radius, convex_radius), world_position);
        if (result)
            result.m_storage->rotation = normalize_rotation(rotation);
        return result;
    }

    static auto prepare_static_collision(JPH::RefConst<JPH::Shape> shape, glm::dvec3 world_position)
        -> prepared_static_collision {
        prepared_static_collision result;
        if (!shape || !wz_finite(world_position))
            return result;
        auto storage            = std::make_unique<prepared_static_collision::storage>();
        storage->world_position = world_position;
        storage->shape          = std::move(shape);
        result.m_storage        = std::move(storage);
        return result;
    }

    // Physics-thread install of an already-prepared collider. Ownership is consumed even when its
    // absolute placement is not representable relative to the current Jolt origin.
    auto create_static_collision(prepared_static_collision prepared)
        -> handle_static_collision {
        if (!m_physics_system)
            return {};
        auto resource = install_static_collision(std::move(prepared));
        if (!resource)
            return {};

        const JPH::AABox              affected_bounds = m_body_interface->GetShape(resource->id)->GetWorldSpaceBounds(m_body_interface->GetWorldTransform(resource->id), JPH::Vec3::sOne());
        const handle_static_collision handle =
            m_static_collisions.create({.resource = std::move(resource)});
        m_body_interface->AddBody(m_static_collisions.get(handle)->resource->id, JPH::EActivation::DontActivate);
        wake_dynamic_bodies_overlapping(affected_bounds);
        return handle;
    }

    // Convenience path for callers that do not need off-thread preparation.
    auto create_static_collision(const static_triangle_mesh_collision_desc& desc)
        -> handle_static_collision {
        return create_static_collision(prepare_static_triangle_mesh_collision(desc));
    }

    // Physics-thread replacement consumes a prepared shape. Failure leaves the old collider and
    // stable handle intact; success wakes bodies overlapping either the retired or new AABB.
    auto replace_static_collision(handle_static_collision   handle,
                                  prepared_static_collision prepared) -> bool {
        static_collision_entry* entry = m_static_collisions.get(handle);
        if (!entry || !m_physics_system)
            return false;
        auto replacement = install_static_collision(std::move(prepared));
        if (!replacement)
            return false;

        const JPH::AABox retired_bounds     = m_body_interface->GetShape(entry->resource->id)->GetWorldSpaceBounds(m_body_interface->GetWorldTransform(entry->resource->id), JPH::Vec3::sOne());
        const JPH::AABox replacement_bounds = m_body_interface->GetShape(replacement->id)->GetWorldSpaceBounds(m_body_interface->GetWorldTransform(replacement->id), JPH::Vec3::sOne());

        auto retired = std::move(entry->resource);
        m_body_interface->AddBody(replacement->id, JPH::EActivation::DontActivate);
        m_body_interface->RemoveBody(retired->id);
        m_body_interface->DestroyBody(retired->id);
        entry->resource = std::move(replacement);
        wake_dynamic_bodies_overlapping(retired_bounds);
        wake_dynamic_bodies_overlapping(replacement_bounds);
        // retired's ref-counted shape is released here, after Jolt has dropped every reference to
        // its body.
        return true;
    }

    // Convenience replacement preserves the old API while doing preparation synchronously.
    auto replace_static_collision(handle_static_collision                    handle,
                                  const static_triangle_mesh_collision_desc& desc) -> bool {
        if (!m_static_collisions.get(handle) || !m_physics_system)
            return false;
        return replace_static_collision(handle, prepare_static_triangle_mesh_collision(desc));
    }

    auto destroy(handle_static_collision handle) noexcept -> void {
        if (static_collision_entry* entry = m_static_collisions.get(handle); entry && m_body_interface) {
            const JPH::AABox affected_bounds = m_body_interface->GetShape(entry->resource->id)->GetWorldSpaceBounds(m_body_interface->GetWorldTransform(entry->resource->id), JPH::Vec3::sOne());
            m_body_interface->RemoveBody(entry->resource->id);
            m_body_interface->DestroyBody(entry->resource->id);
            wake_dynamic_bodies_overlapping(affected_bounds);
        }
        m_static_collisions.destroy(handle);
    }

    // Returns a default (origin, identity) transform for a dead handle, matching this codebase's
    // existing silent-no-op convention for dead handles elsewhere (object_pool::get, etc.).
    auto get_transform(handle_rigid_body handle) const noexcept -> rigid_body_transform {
        const rigid_body_entry* entry = m_bodies.get(handle);
        if (!entry || !m_body_interface)
            return {};

        JPH::RVec3 position;
        JPH::Quat  rotation;
        m_body_interface->GetPositionAndRotation(entry->id, position, rotation);
        return {
            .position = glm::vec3{position.GetX(), position.GetY(), position.GetZ()},
            .rotation = glm::quat{rotation.GetW(), rotation.GetX(), rotation.GetY(), rotation.GetZ()},
        };
    }

    auto get_world_transform(handle_rigid_body handle) const noexcept -> rigid_body_world_transform {
        const rigid_body_entry* entry = m_bodies.get(handle);
        if (!entry || !m_body_interface)
            return {};

        JPH::RVec3 position;
        JPH::Quat  rotation;
        m_body_interface->GetPositionAndRotation(entry->id, position, rotation);
        return {
            .position = local_to_world_unchecked(glm::vec3{position.GetX(), position.GetY(), position.GetZ()}
              ),
            .rotation = glm::quat{rotation.GetW(), rotation.GetX(), rotation.GetY(), rotation.GetZ()},
        };
    }

    auto reset() noexcept -> void {
        if (m_physics_system)
            for (auto& entry : m_hinges.items())
                m_physics_system->RemoveConstraint(entry.constraint.GetPtr());
        m_hinges.clear();
        if (m_body_interface) {
            for (rigid_body_entry& entry : m_bodies.items()) {
                m_body_interface->RemoveBody(entry.id);
                m_body_interface->DestroyBody(entry.id);
            }
            for (static_collision_entry& entry : m_static_collisions.items()) {
                if (entry.resource) {
                    m_body_interface->RemoveBody(entry.resource->id);
                    m_body_interface->DestroyBody(entry.resource->id);
                }
            }
        }
        m_bodies.clear();
        m_static_collisions.clear();
        m_body_interface = nullptr;
        m_physics_system.reset();
        m_object_layer_pair_filter.reset();
        m_object_vs_broad_phase_filter.reset();
        m_broad_phase_layer_interface.reset();
        m_job_system.reset();
        m_temp_allocator.reset();
        m_world_origin    = glm::dvec3{0.0};
        m_origin_velocity = glm::dvec3{0.0};
    }

private:
    struct rigid_body_entry {
        JPH::BodyID id;
        bool        dynamic{false};
    };
    struct hinge_entry {
        JPH::Ref<JPH::HingeConstraint> constraint;
    };

    struct static_collision_resource {
        // prepared keeps the ref-counted shape (and, through it, its Jolt-owned BVH storage)
        // alive for as long as this resource exists.
        prepared_static_collision prepared;
        JPH::BodyID               id;
    };

    struct static_collision_entry {
        std::unique_ptr<static_collision_resource> resource;
    };

    static auto to_jolt(const glm::dvec3& value) noexcept -> JPH::Vec3 {
        return JPH::Vec3{static_cast<float>(value.x), static_cast<float>(value.y), static_cast<float>(value.z)};
    }

    static auto to_jolt(const glm::vec3& value) noexcept -> JPH::Vec3 {
        return JPH::Vec3{value.x, value.y, value.z};
    }

    static auto to_glm(const JPH::Vec3& value) noexcept -> glm::vec3 {
        return glm::vec3{value.GetX(), value.GetY(), value.GetZ()};
    }

    static auto to_double(const JPH::Vec3& value) noexcept -> glm::dvec3 {
        return glm::dvec3{static_cast<double>(value.GetX()), static_cast<double>(value.GetY()), static_cast<double>(value.GetZ())};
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

    static auto wz_finite(const JPH::Vec3& value) noexcept -> bool {
        return std::isfinite(value.GetX()) && std::isfinite(value.GetY()) && std::isfinite(value.GetZ());
    }

    // Jolt is built without JPH_DOUBLE_PRECISION here, so its Real is float — the same bound
    // btScalar used to enforce for Bullet.
    static auto wz_representable(double value) noexcept -> bool {
        constexpr double limit = static_cast<double>(std::numeric_limits<float>::max());
        return std::isfinite(value) && value >= -limit && value <= limit;
    }

    static auto wz_representable(const glm::dvec3& value) noexcept -> bool {
        return wz_representable(value.x) && wz_representable(value.y) && wz_representable(value.z);
    }

    static auto wz_valid_rotation(const glm::quat& rotation) noexcept -> bool {
        if (!wz_finite(rotation))
            return false;
        const double length_squared = static_cast<double>(rotation.w) * rotation.w + static_cast<double>(rotation.x) * rotation.x +
                                      static_cast<double>(rotation.y) * rotation.y + static_cast<double>(rotation.z) * rotation.z;
        return std::isfinite(length_squared) && length_squared > static_cast<double>(std::numeric_limits<float>::epsilon());
    }

    // Unit rotations pass unchanged: normalizing again moves the last bit, and a saved rotation
    // must restore exactly.
    static auto normalize_rotation(const glm::quat& rotation) noexcept -> glm::quat {
        const double length_squared = static_cast<double>(rotation.w) * rotation.w + static_cast<double>(rotation.x) * rotation.x +
                                      static_cast<double>(rotation.y) * rotation.y + static_cast<double>(rotation.z) * rotation.z;
        if (std::abs(length_squared - 1.0) <= 1e-6)
            return rotation;
        const float inverse_length = static_cast<float>(1.0 / std::sqrt(length_squared));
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
        if (!wz_representable(precise_local))
            return false;
        out_local_position = glm::vec3{precise_local};
        return wz_finite(out_local_position);
    }

    auto local_to_world_unchecked(const glm::vec3& local_position) const noexcept -> glm::dvec3 {
        return m_world_origin + glm::dvec3{local_position};
    }

    // Restricted to the moving layer: only dynamic bodies can be asleep/need waking, matching
    // wz_active's own dynamic-only definition of "active".
    auto wake_dynamic_bodies_overlapping(const JPH::AABox& affected_bounds) noexcept -> void {
        if (!m_body_interface)
            return;
        m_body_interface->ActivateBodiesInAABox(
            affected_bounds,
            JPH::SpecifiedBroadPhaseLayerFilter{physics_broad_phase_layers::moving},
            JPH::SpecifiedObjectLayerFilter{physics_layers::moving});
    }

    auto install_static_collision(prepared_static_collision prepared)
        -> std::unique_ptr<static_collision_resource> {
        if (!prepared.m_storage || !prepared.m_storage->shape || !m_physics_system)
            return {};

        glm::vec3 local_position;
        if (!try_world_to_local(prepared.m_storage->world_position, local_position))
            return {};
        const glm::quat& rotation = prepared.m_storage->rotation;
        const JPH::Vec3  jolt_position{local_position.x, local_position.y, local_position.z};
        const JPH::Quat  jolt_rotation{rotation.x, rotation.y, rotation.z, rotation.w};

        const JPH::AABox bounds = prepared.m_storage->shape->GetWorldSpaceBounds(
            JPH::Mat44::sRotationTranslation(jolt_rotation, jolt_position),
            JPH::Vec3::sOne());
        if (!wz_finite(bounds.mMin) || !wz_finite(bounds.mMax))
            return {};

        JPH::BodyCreationSettings settings(
            prepared.m_storage->shape.GetPtr(),
            jolt_position,
            jolt_rotation,
            JPH::EMotionType::Static,
            physics_layers::non_moving);
        JPH::Body* body = m_body_interface->CreateBody(settings);
        if (!body)
            return {};

        auto resource      = std::make_unique<static_collision_resource>();
        resource->prepared = std::move(prepared);
        resource->id       = body->GetID();
        return resource;
    }

    class contact_listener final : public JPH::ContactListener {
    public:
        struct found_impact {
            JPH::BodyID first, second;
            JPH::uint64 first_data{}, second_data{};
            glm::vec3   first_point{}, second_point{};
            float       speed{};
        };
        float                     floor{};
        std::vector<found_impact> v_found;

        auto OnContactAdded(const JPH::Body& first, const JPH::Body& second, const JPH::ContactManifold& manifold, JPH::ContactSettings&) -> void override {
            if (floor <= 0)
                return;
            const auto  on_first  = manifold.GetWorldSpaceContactPointOn1(0);
            const auto  on_second = manifold.GetWorldSpaceContactPointOn2(0);
            const float speed     = (first.GetPointVelocity(on_first) - second.GetPointVelocity(on_first)).Dot(manifold.mWorldSpaceNormal);
            if (speed >= floor)
                v_found.push_back({first.GetID(), second.GetID(), first.GetUserData(), second.GetUserData(), to_glm(first.GetWorldTransform().InversedRotationTranslation() * on_first), to_glm(second.GetWorldTransform().InversedRotationTranslation() * on_second), speed});
        }
    };

    contact_listener                                            m_contact_listener;
    std::unique_ptr<JPH::TempAllocatorImpl>                     m_temp_allocator;
    std::unique_ptr<JPH::JobSystemSingleThreaded>               m_job_system;
    std::unique_ptr<physics_broad_phase_layer_interface>        m_broad_phase_layer_interface;
    std::unique_ptr<physics_object_vs_broad_phase_layer_filter> m_object_vs_broad_phase_filter;
    std::unique_ptr<physics_object_layer_pair_filter>           m_object_layer_pair_filter;
    std::unique_ptr<JPH::PhysicsSystem>                         m_physics_system;
    JPH::BodyInterface*                                         m_body_interface{nullptr};
    object_pool<rigid_body_entry, handle_rigid_body>            m_bodies;
    object_pool<hinge_entry, handle_hinge>                      m_hinges;
    JPH::CollisionGroup::GroupID                                m_last_collision_group{};
    object_pool<static_collision_entry, handle_static_collision>
               m_static_collisions;
    glm::dvec3 m_world_origin{0.0};
    glm::dvec3 m_origin_velocity{0.0};
};
