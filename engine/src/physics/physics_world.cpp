#include "stok/physics/physics_world.hpp"

#include "stok/core/debug_draw.hpp"
#include "stok/core/frame_stats.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"

#include <Jolt/Jolt.h>

#include <Jolt/Core/Factory.h>
#include <Jolt/Core/JobSystemSingleThreaded.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyInterface.h>
#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Character/CharacterVirtual.h>
#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/ContactListener.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/ShapeCast.h>
#include <Jolt/Physics/Collision/ObjectLayer.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/NarrowPhaseQuery.h>
#include <Jolt/Physics/PhysicsSettings.h>
#include <Jolt/Physics/Constraints/SwingTwistConstraint.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/Ragdoll/Ragdoll.h>
#include <Jolt/Skeleton/Skeleton.h>
#include <Jolt/RegisterTypes.h>

#include <algorithm>
#include <chrono>
#include <map>
#include <mutex>
#include <set>
#include <tuple>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <mutex>
#include <unordered_map>

namespace stok {

STOK_DEFINE_LOG_CATEGORY(PhysicsLog, "physics")

namespace {

// Jolt's global setup (allocator, type registry, trace) is shared by all worlds of the process.
std::mutex joltMutex;
int joltUsers = 0;

void joltTrace(const char *format, ...) {
    char buffer[1024];
    va_list args;
    va_start(args, format);
    std::vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    STOK_LOG_DEBUG(PhysicsLog, "jolt: {}", buffer);
}

#ifdef JPH_ENABLE_ASSERTS
bool joltAssert(const char *expression, const char *message, const char *file, JPH::uint line) {
    STOK_LOG_ERROR(PhysicsLog, "jolt assert failed: {} {} ({}:{})", expression, message != nullptr ? message : "", file, line);
    return true; // break into the debugger
}
#endif

void joltAcquire() {
    std::lock_guard lock(joltMutex);
    if (joltUsers++ == 0) {
        JPH::RegisterDefaultAllocator();
        JPH::Trace = joltTrace;
#ifdef JPH_ENABLE_ASSERTS
        JPH::AssertFailed = joltAssert;
#endif
        JPH::Factory::sInstance = new JPH::Factory();
        JPH::RegisterTypes();
    }
}

void joltRelease() {
    std::lock_guard lock(joltMutex);
    if (--joltUsers == 0) {
        JPH::UnregisterTypes();
        delete JPH::Factory::sInstance;
        JPH::Factory::sInstance = nullptr;
    }
}

JPH::Vec3 toJolt(const glm::vec3 &v) { return JPH::Vec3(v.x, v.y, v.z); }
JPH::Quat toJolt(const glm::quat &q) { return JPH::Quat(q.x, q.y, q.z, q.w).Normalized(); }
glm::vec3 fromJolt(JPH::Vec3Arg v) { return {v.GetX(), v.GetY(), v.GetZ()}; }
glm::quat fromJolt(JPH::QuatArg q) { return glm::quat(q.GetW(), q.GetX(), q.GetY(), q.GetZ()); }

bool finite(const glm::vec3 &v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }
bool finite(const glm::quat &q) { return std::isfinite(q.x) && std::isfinite(q.y) && std::isfinite(q.z) && std::isfinite(q.w); }

std::vector<PhysicsLayerDesc> defaultLayers() {
    return {{"static", true, {"dynamic", "character"}},
            {"dynamic", false, {"static", "dynamic", "character", "trigger"}},
            {"character", false, {"static", "dynamic", "character", "trigger"}},
            {"trigger", false, {"dynamic", "character"}}};
}

constexpr JPH::BroadPhaseLayer BP_STATIC(0);
constexpr JPH::BroadPhaseLayer BP_MOVING(1);

} // namespace

struct PhysicsWorld::Impl {
    // ---- layers
    struct Layer {
        std::string name;
        bool isStatic = false;
        uint16_t collides = 0; // bit n: collides with layer n (symmetric)
    };
    std::vector<Layer> layers;

    class BroadPhaseLayers final : public JPH::BroadPhaseLayerInterface {
      public:
        const std::vector<Layer> *layers = nullptr;
        JPH::uint GetNumBroadPhaseLayers() const override { return 2; }
        JPH::BroadPhaseLayer GetBroadPhaseLayer(JPH::ObjectLayer layer) const override { return (*layers)[layer].isStatic ? BP_STATIC : BP_MOVING; }
#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
        const char *GetBroadPhaseLayerName(JPH::BroadPhaseLayer layer) const override { return layer == BP_STATIC ? "static" : "moving"; }
#endif
    };
    class ObjectVsBroadPhase final : public JPH::ObjectVsBroadPhaseLayerFilter {
      public:
        const std::vector<Layer> *layers = nullptr;
        bool ShouldCollide(JPH::ObjectLayer layer, JPH::BroadPhaseLayer broadPhase) const override {
            const bool wantStatic = broadPhase == BP_STATIC;
            for (size_t other = 0; other < layers->size(); ++other) {
                if ((*layers)[other].isStatic == wantStatic && ((*layers)[layer].collides >> other & 1u) != 0) {
                    return true;
                }
            }
            return false;
        }
    };
    class PairFilter final : public JPH::ObjectLayerPairFilter {
      public:
        const std::vector<Layer> *layers = nullptr;
        bool ShouldCollide(JPH::ObjectLayer a, JPH::ObjectLayer b) const override { return ((*layers)[a].collides >> b & 1u) != 0; }
    };
    BroadPhaseLayers broadPhaseLayers;
    ObjectVsBroadPhase objectVsBroadPhase;
    PairFilter pairFilter;

    // ---- Jolt objects
    std::unique_ptr<JPH::TempAllocatorImpl> tempAllocator;
    std::unique_ptr<JPH::JobSystemSingleThreaded> jobSystem;
    std::unique_ptr<JPH::PhysicsSystem> system;
    int collisionSteps = 1;
    bool joltHeld = false;

    // ---- our bookkeeping
    struct Record {
        PhysicsShapeDesc shape;
        PhysicsBodyType type = PhysicsBodyType::Dynamic;
        uint8_t layer = 0;
        uint8_t surface = 0;
        uint64_t userData = 0;
        bool sensor = false;
        bool contactEvents = false;
        bool character = false; // the inner body of a character: managed by it
    };

    // ---- characters
    struct Character {
        JPH::Ref<JPH::CharacterVirtual> controller;
        JPH::RefConst<JPH::Shape> stand;
        JPH::RefConst<JPH::Shape> crouch;
        float standHalf = 0.0f; // half height of the cylinder part
        float crouchHalf = 0.0f;
        float standHeight = 0.0f;
        float crouchHeight = 0.0f;
        float stepHeight = 0.0f;
        float jumpHeight = 0.0f;
        float radius = 0.0f;
        bool crouched = false;
        uint8_t layer = 0;
        PhysicsBodyId body;
    };
    std::unordered_map<uint32_t, Character> characters;
    uint32_t nextCharacter = 0;
    std::unordered_map<uint32_t, Record> bodies;
    // ---- ragdolls (Task 13.4): body i > 0 is joined to its parent by constraint i - 1
    struct RagdollRecord {
        JPH::Ref<JPH::Ragdoll> ragdoll;
        std::vector<PhysicsBodyId> bodies;
        std::vector<int32_t> parents;
        float driveTorque = 0.0f;
    };
    std::unordered_map<uint32_t, RagdollRecord> ragdolls;
    uint32_t nextRagdoll = 0;
    uint32_t nextRagdollGroup = 1;
    void dropRagdoll(RagdollRecord &record) {
        for (const PhysicsBodyId id : record.bodies) {
            bodies.erase(id.value);
        }
        record.ragdoll->RemoveFromPhysicsSystem(); // the Ragdoll destroys its bodies and constraints when the last reference goes
    }
    std::vector<std::string> surfaces;
    mutable PhysicsStats stats; // the query counters change in const methods

    // ---- contact events
    class Contacts final : public JPH::ContactListener {
      public:
        Impl *impl = nullptr;
        std::mutex mutex; // Jolt may call from several job threads
        struct Pair {
            int shapes = 0; // touching sub shape pairs
            PhysicsContactEvent info;
        };
        std::map<std::pair<uint32_t, uint32_t>, Pair> pairs; // key: the two body ids, lower first
        std::vector<PhysicsContactEvent> pending;

        static std::pair<uint32_t, uint32_t> key(uint32_t x, uint32_t y) { return x < y ? std::make_pair(x, y) : std::make_pair(y, x); }

        void OnContactAdded(const JPH::Body &b1, const JPH::Body &b2, const JPH::ContactManifold &manifold, JPH::ContactSettings &) override {
            const uint32_t i1 = b1.GetID().GetIndexAndSequenceNumber();
            const uint32_t i2 = b2.GetID().GetIndexAndSequenceNumber();
            const Record *r1 = impl->find(PhysicsBodyId{i1});
            const Record *r2 = impl->find(PhysicsBodyId{i2});
            if (r1 == nullptr || r2 == nullptr) {
                return;
            }
            const bool sensor = b1.IsSensor() || b2.IsSensor();
            if (!sensor && !r1->contactEvents && !r2->contactEvents) {
                return;
            }
            const bool swap = b2.IsSensor() && !b1.IsSensor(); // the sensor goes first
            PhysicsContactEvent ev;
            ev.kind = PhysicsContactKind::Begin;
            ev.sensor = sensor;
            ev.a = PhysicsBodyId{swap ? i2 : i1};
            ev.b = PhysicsBodyId{swap ? i1 : i2};
            ev.userDataA = swap ? r2->userData : r1->userData;
            ev.userDataB = swap ? r1->userData : r2->userData;
            const JPH::RVec3 point = swap ? manifold.GetWorldSpaceContactPointOn2(0) : manifold.GetWorldSpaceContactPointOn1(0);
            ev.position = glm::vec3(point.GetX(), point.GetY(), point.GetZ());
            ev.normal = fromJolt(swap ? -manifold.mWorldSpaceNormal : manifold.mWorldSpaceNormal);
            const std::lock_guard<std::mutex> lock(mutex);
            Pair &pair = pairs[key(i1, i2)];
            if (pair.shapes++ == 0) {
                pair.info = ev;
                pending.push_back(ev);
            }
        }
        void OnContactRemoved(const JPH::SubShapeIDPair &sub) override {
            const std::lock_guard<std::mutex> lock(mutex);
            const auto it = pairs.find(key(sub.GetBody1ID().GetIndexAndSequenceNumber(), sub.GetBody2ID().GetIndexAndSequenceNumber()));
            if (it == pairs.end()) {
                return;
            }
            if (--it->second.shapes <= 0) {
                PhysicsContactEvent ev = it->second.info;
                ev.kind = PhysicsContactKind::End;
                ev.position = glm::vec3(0.0f);
                ev.normal = glm::vec3(0.0f);
                pending.push_back(ev);
                pairs.erase(it);
            }
        }
    };
    Contacts contacts;
    std::vector<PhysicsContactEvent> events; // of the last step

    // ---- queries
    class MaskFilter final : public JPH::ObjectLayerFilter {
      public:
        explicit MaskFilter(uint32_t mask) : mask_(mask) {}
        bool ShouldCollide(JPH::ObjectLayer layer) const override { return (mask_ >> layer & 1u) != 0; }

      private:
        uint32_t mask_;
    };
    class IgnoreFilter final : public JPH::BodyFilter {
      public:
        explicit IgnoreFilter(uint32_t ignore) : ignore_(ignore) {}
        bool ShouldCollide(const JPH::BodyID &id) const override { return id.GetIndexAndSequenceNumber() != ignore_; }

      private:
        uint32_t ignore_;
    };
    // normal of the body's surface at `point`, towards `towards`
    glm::vec3 surfaceNormal(const JPH::BodyID &id, JPH::SubShapeID sub, const glm::vec3 &point, const glm::vec3 &towards) const {
        JPH::BodyLockRead lock(system->GetBodyLockInterface(), id);
        glm::vec3 n(0, 1, 0);
        if (lock.Succeeded()) {
            n = fromJolt(lock.GetBody().GetWorldSpaceSurfaceNormal(sub, JPH::RVec3(point.x, point.y, point.z)));
        }
        return glm::dot(n, towards) > 0.0f ? n : -n; // a hit from inside would otherwise report the outward normal
    }
    PhysicsHit makeHit(const JPH::BodyID &id, JPH::SubShapeID sub, const glm::vec3 &point, float distance, const glm::vec3 &towards) const {
        PhysicsHit hit;
        hit.body = PhysicsBodyId{id.GetIndexAndSequenceNumber()};
        hit.position = point;
        hit.distance = distance;
        hit.normal = surfaceNormal(id, sub, point, towards);
        if (const Record *record = find(hit.body)) {
            hit.surface = record->surface;
            hit.userData = record->userData;
        }
        return hit;
    }
    static bool validRay(const glm::vec3 &origin, const glm::vec3 &direction, float maxDistance) {
        return finite(origin) && finite(direction) && glm::dot(direction, direction) > 1e-12f && std::isfinite(maxDistance) && maxDistance > 0.0f;
    }

    ~Impl() {
        characters.clear(); // a character removes its inner body from the system
        for (auto &entry : ragdolls) {
            dropRagdoll(entry.second);
        }
        ragdolls.clear();
        system.reset();
        jobSystem.reset();
        tempAllocator.reset();
        if (joltHeld) {
            joltRelease();
        }
    }

    JPH::BodyInterface &bodyInterface() { return system->GetBodyInterface(); }
    const JPH::BodyInterface &bodyInterface() const { return system->GetBodyInterface(); }
    const Record *find(PhysicsBodyId id) const {
        const auto it = bodies.find(id.value);
        return it == bodies.end() ? nullptr : &it->second;
    }
    static JPH::BodyID joltId(PhysicsBodyId id) { return JPH::BodyID(id.value); }
    int layerByName(std::string_view name) const {
        for (size_t i = 0; i < layers.size(); ++i) {
            if (layers[i].name == name) {
                return static_cast<int>(i);
            }
        }
        return -1;
    }
};

PhysicsWorld::PhysicsWorld() = default;
PhysicsWorld::~PhysicsWorld() = default;

std::unique_ptr<PhysicsWorld> PhysicsWorld::create(const PhysicsConfig &config, std::string *error) {
    STOK_PROFILE_ZONE("PhysicsWorld::create");
    auto fail = [&](const std::string &message) -> std::unique_ptr<PhysicsWorld> {
        if (error != nullptr) {
            *error = message;
        }
        return nullptr;
    };
    if (config.maxBodies == 0 || config.collisionSteps < 1 || !finite(config.gravity)) {
        return fail("physics config: maxBodies must be > 0, collisionSteps >= 1 and gravity finite");
    }
    const std::vector<PhysicsLayerDesc> descs = config.layers.empty() ? defaultLayers() : config.layers;
    if (descs.size() > MAX_PHYSICS_LAYERS) {
        return fail("physics config: at most " + std::to_string(MAX_PHYSICS_LAYERS) + " layers, got " + std::to_string(descs.size()));
    }

    std::unique_ptr<PhysicsWorld> world(new PhysicsWorld());
    world->impl_ = std::make_unique<Impl>();
    Impl &impl = *world->impl_;
    for (const PhysicsLayerDesc &desc : descs) {
        if (desc.name.empty() || impl.layerByName(desc.name) >= 0) {
            return fail("physics config: layer name \"" + desc.name + "\" is empty or defined twice");
        }
        impl.layers.push_back({desc.name, desc.isStatic, 0});
    }
    for (size_t i = 0; i < descs.size(); ++i) {
        for (const std::string &other : descs[i].collidesWith) {
            const int j = impl.layerByName(other);
            if (j < 0) {
                return fail("physics config: layer \"" + descs[i].name + "\" collides with unknown layer \"" + other + "\"");
            }
            impl.layers[i].collides = static_cast<uint16_t>(impl.layers[i].collides | (1u << j));
            impl.layers[static_cast<size_t>(j)].collides = static_cast<uint16_t>(impl.layers[static_cast<size_t>(j)].collides | (1u << i));
        }
    }

    impl.surfaces = config.surfaces.empty() ? std::vector<std::string>{"default"} : config.surfaces;
    if (impl.surfaces.size() > 255) {
        return fail("physics config: at most 255 surfaces");
    }
    for (size_t i = 0; i < impl.surfaces.size(); ++i) {
        if (impl.surfaces[i].empty() || std::find(impl.surfaces.begin(), impl.surfaces.begin() + static_cast<std::ptrdiff_t>(i), impl.surfaces[i]) != impl.surfaces.begin() + static_cast<std::ptrdiff_t>(i)) {
            return fail("physics config: surface name \"" + impl.surfaces[i] + "\" is empty or defined twice");
        }
    }

    joltAcquire();
    impl.joltHeld = true;
    impl.broadPhaseLayers.layers = &impl.layers;
    impl.objectVsBroadPhase.layers = &impl.layers;
    impl.pairFilter.layers = &impl.layers;
    impl.tempAllocator = std::make_unique<JPH::TempAllocatorImpl>(config.tempAllocatorBytes);
    impl.jobSystem = std::make_unique<JPH::JobSystemSingleThreaded>(JPH::cMaxPhysicsJobs);
    impl.system = std::make_unique<JPH::PhysicsSystem>();
    impl.system->Init(config.maxBodies, 0, config.maxBodyPairs, config.maxContactConstraints, impl.broadPhaseLayers, impl.objectVsBroadPhase, impl.pairFilter);
    impl.system->SetGravity(toJolt(config.gravity));
    impl.collisionSteps = config.collisionSteps;
    impl.contacts.impl = &impl;
    impl.system->SetContactListener(&impl.contacts);
    STOK_LOG_INFO(PhysicsLog, "world created: {} layers, up to {} bodies, gravity ({}, {}, {})", impl.layers.size(), config.maxBodies, config.gravity.x,
                  config.gravity.y, config.gravity.z);
    return world;
}

PhysicsBodyId PhysicsWorld::createBody(const PhysicsBodyDesc &desc, std::string *error) {
    STOK_PROFILE_ZONE("PhysicsWorld::createBody");
    Impl &impl = *impl_;
    auto fail = [&](const std::string &message) {
        if (error != nullptr) {
            *error = message;
        }
        return PhysicsBodyId{};
    };
    const PhysicsShapeDesc &s = desc.shape;
    auto positive = [](float v) { return std::isfinite(v) && v > 0.0f; };
    switch (s.kind) {
    case PhysicsShapeKind::Box:
        if (!finite(s.halfExtents) || !positive(s.halfExtents.x) || !positive(s.halfExtents.y) || !positive(s.halfExtents.z)) {
            return fail("body: box half extents must be finite and > 0");
        }
        break;
    case PhysicsShapeKind::Sphere:
        if (!positive(s.radius)) {
            return fail("body: sphere radius must be finite and > 0");
        }
        break;
    case PhysicsShapeKind::Capsule:
        if (!positive(s.radius) || !std::isfinite(s.halfHeight) || s.halfHeight < 0.0f) {
            return fail("body: capsule radius must be > 0 and halfHeight >= 0, both finite");
        }
        break;
    }
    if (!finite(desc.position) || !finite(desc.rotation) || !finite(desc.linearVelocity)) {
        return fail("body: position, rotation and velocity must be finite");
    }
    if (!std::isfinite(desc.mass) || desc.mass < 0.0f || !std::isfinite(desc.friction) || desc.friction < 0.0f || !std::isfinite(desc.restitution) ||
        desc.restitution < 0.0f || !std::isfinite(desc.linearDamping) || desc.linearDamping < 0.0f || !std::isfinite(desc.angularDamping) ||
        desc.angularDamping < 0.0f || !std::isfinite(desc.gravityFactor)) {
        return fail("body: mass, friction, restitution and damping must be finite and >= 0");
    }
    int surface = 0;
    if (!desc.surface.empty()) {
        surface = -1;
        for (size_t i = 0; i < impl.surfaces.size(); ++i) {
            if (impl.surfaces[i] == desc.surface) {
                surface = static_cast<int>(i);
            }
        }
        if (surface < 0) {
            return fail("body: unknown surface \"" + desc.surface + "\"");
        }
    }
    const std::string layerName = !desc.layer.empty() ? desc.layer : (desc.type == PhysicsBodyType::Static ? "static" : "dynamic");
    const int layer = impl.layerByName(layerName);
    if (layer < 0) {
        return fail("body: unknown layer \"" + layerName + "\"");
    }
    const bool isStaticType = desc.type == PhysicsBodyType::Static;
    if (desc.sensor && desc.type == PhysicsBodyType::Dynamic) {
        return fail("body: a sensor must be Static or Kinematic");
    }
    if (impl.layers[static_cast<size_t>(layer)].isStatic != isStaticType) {
        return fail(std::string("body: ") + (isStaticType ? "a static body needs a static layer" : "a moving body cannot be in the static layer") + ", \"" +
                    layerName + "\" is " + (isStaticType ? "not static" : "static"));
    }

    JPH::RefConst<JPH::Shape> shape;
    JPH::ShapeSettings::ShapeResult result;
    switch (s.kind) {
    case PhysicsShapeKind::Box: {
        const float convex = std::min(JPH::cDefaultConvexRadius, std::min({s.halfExtents.x, s.halfExtents.y, s.halfExtents.z}));
        result = JPH::BoxShapeSettings(toJolt(s.halfExtents), convex).Create();
        break;
    }
    case PhysicsShapeKind::Sphere: result = JPH::SphereShapeSettings(s.radius).Create(); break;
    case PhysicsShapeKind::Capsule: result = s.halfHeight > 0.0f ? JPH::CapsuleShapeSettings(s.halfHeight, s.radius).Create() : JPH::SphereShapeSettings(s.radius).Create(); break;
    }
    if (result.HasError()) {
        return fail(std::string("body: cannot build the shape: ") + result.GetError().c_str());
    }
    shape = result.Get();

    const JPH::EMotionType motion = desc.type == PhysicsBodyType::Static      ? JPH::EMotionType::Static
                                    : desc.type == PhysicsBodyType::Kinematic ? JPH::EMotionType::Kinematic
                                                                              : JPH::EMotionType::Dynamic;
    JPH::BodyCreationSettings settings(shape, toJolt(desc.position), toJolt(desc.rotation), motion, static_cast<JPH::ObjectLayer>(layer));
    settings.mFriction = desc.friction;
    settings.mRestitution = desc.restitution;
    settings.mLinearDamping = desc.linearDamping;
    settings.mAngularDamping = desc.angularDamping;
    settings.mGravityFactor = desc.gravityFactor;
    settings.mAllowSleeping = desc.allowSleeping;
    settings.mUserData = desc.userData;
    settings.mIsSensor = desc.sensor;
    settings.mLinearVelocity = toJolt(desc.linearVelocity);
    if (desc.type == PhysicsBodyType::Dynamic && desc.mass > 0.0f) {
        settings.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
        settings.mMassPropertiesOverride.mMass = desc.mass;
    }
    const JPH::BodyID id = impl.bodyInterface().CreateAndAddBody(settings, isStaticType ? JPH::EActivation::DontActivate : JPH::EActivation::Activate);
    if (id.IsInvalid()) {
        return fail("body: the world is full (maxBodies " + std::to_string(impl.system->GetMaxBodies()) + ")");
    }
    const PhysicsBodyId out{id.GetIndexAndSequenceNumber()};
    impl.bodies[out.value] = {desc.shape, desc.type, static_cast<uint8_t>(layer), static_cast<uint8_t>(surface), desc.userData, desc.sensor, desc.contactEvents};
    ++impl.stats.bodiesCreated;
    return out;
}

bool PhysicsWorld::destroyBody(PhysicsBodyId id) {
    Impl &impl = *impl_;
    if (impl.find(id) == nullptr || impl.find(id)->character) {
        return false;
    }
    impl.bodyInterface().RemoveBody(Impl::joltId(id));
    impl.bodyInterface().DestroyBody(Impl::joltId(id));
    impl.bodies.erase(id.value);
    ++impl.stats.bodiesDestroyed;
    return true;
}

bool PhysicsWorld::alive(PhysicsBodyId id) const { return impl_->find(id) != nullptr; }

bool PhysicsWorld::step(float dt) {
    STOK_PROFILE_ZONE("PhysicsWorld::step");
    Impl &impl = *impl_;
    if (!std::isfinite(dt) || dt <= 0.0f || dt > 0.25f) {
        return false;
    }
    impl.contacts.pending.clear();
    const auto start = std::chrono::steady_clock::now();
    const JPH::EPhysicsUpdateError errors = impl.system->Update(dt, impl.collisionSteps, impl.tempAllocator.get(), impl.jobSystem.get());
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    ++impl.stats.steps;
    impl.stats.lastStepMs = ms;
    impl.stats.totalStepMs += ms;
    if (errors != JPH::EPhysicsUpdateError::None) {
        ++impl.stats.updateErrors;
        STOK_LOG_WARN(PhysicsLog, "step {} ran out of contact memory (error flags {}); raise maxBodyPairs or maxContactConstraints", impl.stats.steps,
                      static_cast<uint32_t>(errors));
    }
    impl.events = std::move(impl.contacts.pending);
    impl.contacts.pending.clear();
    std::sort(impl.events.begin(), impl.events.end(), [](const PhysicsContactEvent &x, const PhysicsContactEvent &y) {
        return std::tie(x.a.value, x.b.value, x.kind) < std::tie(y.a.value, y.b.value, y.kind);
    });
    impl.stats.lastStepEvents = static_cast<int64_t>(impl.events.size());
    for (const PhysicsContactEvent &ev : impl.events) {
        ++(ev.kind == PhysicsContactKind::Begin ? impl.stats.contactBegins : impl.stats.contactEnds);
    }
    return true;
}

namespace {

JPH::RefConst<JPH::Shape> characterShape(float radius, float height) {
    const float half = (height - 2.0f * radius) * 0.5f;
    JPH::RefConst<JPH::Shape> capsule = JPH::CapsuleShapeSettings(half, radius).Create().Get();
    return JPH::RotatedTranslatedShapeSettings(JPH::Vec3(0.0f, height * 0.5f, 0.0f), JPH::Quat::sIdentity(), capsule).Create().Get(); // origin at the feet
}

} // namespace

PhysicsCharacterId PhysicsWorld::createCharacter(const PhysicsCharacterDesc &d, std::string *error) {
    STOK_PROFILE_ZONE("PhysicsWorld::createCharacter");
    Impl &impl = *impl_;
    auto fail = [&](const std::string &message) {
        if (error != nullptr) {
            *error = message;
        }
        return PhysicsCharacterId{};
    };
    auto positive = [](float v) { return std::isfinite(v) && v > 0.0f; };
    if (!finite(d.position) || !positive(d.radius) || !positive(d.height) || !positive(d.crouchHeight) || !positive(d.mass)) {
        return fail("character: position, radius, height, crouchHeight and mass must be finite and > 0");
    }
    if (d.height <= 2.0f * d.radius || d.crouchHeight <= 2.0f * d.radius || d.crouchHeight > d.height) {
        return fail("character: height and crouchHeight must exceed 2 * radius, and crouchHeight must not exceed height");
    }
    if (!std::isfinite(d.maxSlopeDegrees) || d.maxSlopeDegrees <= 0.0f || d.maxSlopeDegrees >= 90.0f || !std::isfinite(d.stepHeight) || d.stepHeight < 0.0f ||
        !std::isfinite(d.jumpHeight) || d.jumpHeight < 0.0f) {
        return fail("character: maxSlopeDegrees must be in (0, 90), stepHeight and jumpHeight >= 0");
    }
    const int layer = impl.layerByName(d.layer.empty() ? "character" : d.layer);
    if (layer < 0) {
        return fail("character: unknown layer \"" + (d.layer.empty() ? std::string("character") : d.layer) + "\"");
    }
    if (impl.layers[static_cast<size_t>(layer)].isStatic) {
        return fail("character: the layer must be a moving layer");
    }

    Impl::Character c;
    c.radius = d.radius;
    c.standHeight = d.height;
    c.crouchHeight = d.crouchHeight;
    c.standHalf = (d.height - 2.0f * d.radius) * 0.5f;
    c.crouchHalf = (d.crouchHeight - 2.0f * d.radius) * 0.5f;
    c.stepHeight = d.stepHeight;
    c.jumpHeight = d.jumpHeight;
    c.layer = static_cast<uint8_t>(layer);
    c.stand = characterShape(d.radius, d.height);
    c.crouch = characterShape(d.radius, d.crouchHeight);

    JPH::Ref<JPH::CharacterVirtualSettings> settings = new JPH::CharacterVirtualSettings;
    settings->mMass = d.mass;
    settings->mMaxSlopeAngle = JPH::DegreesToRadians(d.maxSlopeDegrees);
    settings->mShape = c.stand;
    settings->mUp = JPH::Vec3::sAxisY();
    settings->mSupportingVolume = JPH::Plane(JPH::Vec3::sAxisY(), -d.radius); // only the rounded bottom supports
    settings->mInnerBodyShape = c.stand;
    settings->mInnerBodyLayer = static_cast<JPH::ObjectLayer>(layer);
    c.controller = new JPH::CharacterVirtual(settings, JPH::RVec3(d.position.x, d.position.y, d.position.z), JPH::Quat::sIdentity(), d.userData, impl.system.get());
    const JPH::BodyID inner = c.controller->GetInnerBodyID();
    if (inner.IsInvalid()) {
        return fail("character: the world is full (no body left for the character)");
    }
    c.body = PhysicsBodyId{inner.GetIndexAndSequenceNumber()};
    impl.bodies[c.body.value] = {PhysicsShapeDesc::capsule(d.radius, c.standHalf), PhysicsBodyType::Kinematic, c.layer, 0, d.userData, false, d.contactEvents, true};
    const PhysicsCharacterId id{impl.nextCharacter++};
    impl.characters[id.value] = std::move(c);
    ++impl.stats.characters;
    STOK_LOG_INFO(PhysicsLog, "character {} created: height {} radius {} slope {} deg step {} jump {}", id.value, d.height, d.radius, d.maxSlopeDegrees, d.stepHeight, d.jumpHeight);
    return id;
}

bool PhysicsWorld::destroyCharacter(PhysicsCharacterId id) {
    Impl &impl = *impl_;
    const auto it = impl.characters.find(id.value);
    if (it == impl.characters.end()) {
        return false;
    }
    impl.bodies.erase(it->second.body.value);
    impl.characters.erase(it); // removes the inner body
    --impl.stats.characters;
    return true;
}

bool PhysicsWorld::characterAlive(PhysicsCharacterId id) const { return impl_->characters.count(id.value) != 0; }

bool PhysicsWorld::updateCharacter(PhysicsCharacterId id, const PhysicsCharacterInput &input, float dt) {
    STOK_PROFILE_ZONE("PhysicsWorld::updateCharacter");
    Impl &impl = *impl_;
    const auto it = impl.characters.find(id.value);
    if (it == impl.characters.end() || !std::isfinite(dt) || dt <= 0.0f || dt > 0.25f || !finite(input.velocity)) {
        return false;
    }
    Impl::Character &c = it->second;
    JPH::CharacterVirtual &ch = *c.controller;
    const JPH::ObjectLayer layer = c.layer;
    const JPH::DefaultBroadPhaseLayerFilter broadPhase = impl.system->GetDefaultBroadPhaseLayerFilter(layer);
    const JPH::DefaultObjectLayerFilter objects = impl.system->GetDefaultLayerFilter(layer);
    const JPH::IgnoreSingleBodyFilter self(ch.GetInnerBodyID());
    const JPH::ShapeFilter shapes;

    if (input.crouch != c.crouched) { // standing up fails where the head would be inside something
        if (ch.SetShape(input.crouch ? c.crouch.GetPtr() : c.stand.GetPtr(), 1.5f * ch.GetCharacterPadding(), broadPhase, objects, self, shapes, *impl.tempAllocator)) {
            c.crouched = input.crouch;
            Impl::Record &record = impl.bodies[c.body.value];
            record.shape = PhysicsShapeDesc::capsule(c.radius, c.crouched ? c.crouchHalf : c.standHalf);
        }
    }

    const JPH::Vec3 gravity = impl.system->GetGravity();
    const JPH::Vec3 up = ch.GetUp();
    const float g = gravity.Length();
    const JPH::Vec3 groundVelocity = ch.GetGroundVelocity();
    const float vertical = ch.GetLinearVelocity().Dot(up);
    const bool towardsGround = vertical - groundVelocity.Dot(up) < 0.1f;
    if (input.fullVelocity) {
        ch.SetLinearVelocity(JPH::Vec3(input.velocity.x, input.velocity.y, input.velocity.z));
        JPH::CharacterVirtual::ExtendedUpdateSettings custom;
        custom.mStickToFloorStepDown = input.velocity.y > 0.0f ? JPH::Vec3::sZero() : -up * c.stepHeight;
        custom.mWalkStairsStepUp = up * c.stepHeight;
        ch.ExtendedUpdate(dt, gravity, custom, broadPhase, objects, self, shapes, *impl.tempAllocator);
        ++impl.stats.characterUpdates;
        return true;
    }
    JPH::Vec3 velocity = up * vertical;
    if (ch.GetGroundState() == JPH::CharacterBase::EGroundState::OnGround && towardsGround) {
        velocity = groundVelocity;
        if (input.jump && g > 0.0f && c.jumpHeight > 0.0f) {
            // gravity is applied in the same update, so the apex of the stepped motion is (v0 - g dt / 2)^2 / 2g; add the half step to hit jumpHeight
            velocity += up * (std::sqrt(2.0f * g * c.jumpHeight) + 0.5f * g * dt);
        }
    }
    velocity += gravity * dt;
    velocity += JPH::Vec3(input.velocity.x, 0.0f, input.velocity.z);
    ch.SetLinearVelocity(velocity);

    JPH::CharacterVirtual::ExtendedUpdateSettings extended;
    extended.mStickToFloorStepDown = -up * c.stepHeight;
    extended.mWalkStairsStepUp = up * c.stepHeight;
    ch.ExtendedUpdate(dt, gravity, extended, broadPhase, objects, self, shapes, *impl.tempAllocator);
    ++impl.stats.characterUpdates;
    return true;
}

std::optional<PhysicsCharacterState> PhysicsWorld::characterState(PhysicsCharacterId id) const {
    const auto it = impl_->characters.find(id.value);
    if (it == impl_->characters.end()) {
        return std::nullopt;
    }
    const Impl::Character &c = it->second;
    const JPH::CharacterVirtual &ch = *c.controller;
    PhysicsCharacterState s;
    const JPH::RVec3 p = ch.GetPosition();
    s.position = {p.GetX(), p.GetY(), p.GetZ()};
    s.velocity = fromJolt(ch.GetLinearVelocity());
    if (ch.GetGroundState() == JPH::CharacterBase::EGroundState::OnGround) {
        s.velocity.y = std::max(s.velocity.y, fromJolt(ch.GetGroundVelocity()).y); // the pull of gravity into the floor is not movement
    }
    switch (ch.GetGroundState()) {
    case JPH::CharacterBase::EGroundState::OnGround: s.ground = PhysicsGround::Ground; break;
    case JPH::CharacterBase::EGroundState::OnSteepGround: s.ground = PhysicsGround::Steep; break;
    default: s.ground = PhysicsGround::Air; break;
    }
    if (ch.IsSupported()) {
        s.groundNormal = fromJolt(ch.GetGroundNormal());
        if (!ch.GetGroundBodyID().IsInvalid()) {
            s.groundBody = PhysicsBodyId{ch.GetGroundBodyID().GetIndexAndSequenceNumber()};
            if (const Impl::Record *record = impl_->find(s.groundBody)) {
                s.groundSurface = record->surface;
            }
        }
    }
    s.crouched = c.crouched;
    s.height = c.crouched ? c.crouchHeight : c.standHeight;
    return s;
}

PhysicsBodyId PhysicsWorld::characterBody(PhysicsCharacterId id) const {
    const auto it = impl_->characters.find(id.value);
    return it == impl_->characters.end() ? PhysicsBodyId{} : it->second.body;
}

bool PhysicsWorld::teleportCharacter(PhysicsCharacterId id, const glm::vec3 &feet) {
    const auto it = impl_->characters.find(id.value);
    if (it == impl_->characters.end() || !finite(feet)) {
        return false;
    }
    it->second.controller->SetPosition(JPH::RVec3(feet.x, feet.y, feet.z));
    it->second.controller->SetLinearVelocity(JPH::Vec3::sZero());
    return true;
}

std::span<const PhysicsContactEvent> PhysicsWorld::contactEvents() const { return impl_->events; }

std::vector<PhysicsBodyId> PhysicsWorld::touching(PhysicsBodyId id) const {
    std::vector<PhysicsBodyId> out;
    for (const auto &[key, pair] : impl_->contacts.pairs) {
        if (key.first == id.value) {
            out.push_back(PhysicsBodyId{key.second});
        } else if (key.second == id.value) {
            out.push_back(PhysicsBodyId{key.first});
        }
    }
    return out;
}

void PhysicsWorld::setGravity(const glm::vec3 &gravity) {
    if (finite(gravity)) {
        impl_->system->SetGravity(toJolt(gravity));
    }
}

glm::vec3 PhysicsWorld::gravity() const { return fromJolt(impl_->system->GetGravity()); }

glm::vec3 PhysicsWorld::position(PhysicsBodyId id) const { return impl_->find(id) ? fromJolt(JPH::Vec3(impl_->bodyInterface().GetPosition(Impl::joltId(id)))) : glm::vec3(0.0f); }
glm::quat PhysicsWorld::rotation(PhysicsBodyId id) const { return impl_->find(id) ? fromJolt(impl_->bodyInterface().GetRotation(Impl::joltId(id))) : glm::quat(1, 0, 0, 0); }
glm::vec3 PhysicsWorld::linearVelocity(PhysicsBodyId id) const { return impl_->find(id) ? fromJolt(impl_->bodyInterface().GetLinearVelocity(Impl::joltId(id))) : glm::vec3(0.0f); }
glm::vec3 PhysicsWorld::angularVelocity(PhysicsBodyId id) const { return impl_->find(id) ? fromJolt(impl_->bodyInterface().GetAngularVelocity(Impl::joltId(id))) : glm::vec3(0.0f); }
bool PhysicsWorld::awake(PhysicsBodyId id) const { return impl_->find(id) != nullptr && impl_->bodyInterface().IsActive(Impl::joltId(id)); }

std::optional<PhysicsBodyType> PhysicsWorld::bodyType(PhysicsBodyId id) const {
    const Impl::Record *record = impl_->find(id);
    return record ? std::optional<PhysicsBodyType>(record->type) : std::nullopt;
}

std::string PhysicsWorld::layerName(PhysicsBodyId id) const {
    const Impl::Record *record = impl_->find(id);
    return record ? impl_->layers[record->layer].name : std::string();
}

uint64_t PhysicsWorld::userData(PhysicsBodyId id) const {
    const Impl::Record *record = impl_->find(id);
    return record ? record->userData : 0;
}

bool PhysicsWorld::setPosition(PhysicsBodyId id, const glm::vec3 &p) {
    const Impl::Record *record = impl_->find(id);
    if (record == nullptr || !finite(p)) {
        return false;
    }
    impl_->bodyInterface().SetPosition(Impl::joltId(id), JPH::RVec3(p.x, p.y, p.z), record->type == PhysicsBodyType::Static ? JPH::EActivation::DontActivate : JPH::EActivation::Activate);
    return true;
}

bool PhysicsWorld::setRotation(PhysicsBodyId id, const glm::quat &q) {
    const Impl::Record *record = impl_->find(id);
    if (record == nullptr || !finite(q) || glm::length(q) < 1e-6f) {
        return false;
    }
    impl_->bodyInterface().SetRotation(Impl::joltId(id), toJolt(q), record->type == PhysicsBodyType::Static ? JPH::EActivation::DontActivate : JPH::EActivation::Activate);
    return true;
}

bool PhysicsWorld::setLinearVelocity(PhysicsBodyId id, const glm::vec3 &v) {
    const Impl::Record *record = impl_->find(id);
    if (record == nullptr || record->type == PhysicsBodyType::Static || !finite(v)) {
        return false;
    }
    impl_->bodyInterface().SetLinearVelocity(Impl::joltId(id), toJolt(v));
    return true;
}

bool PhysicsWorld::setAngularVelocity(PhysicsBodyId id, const glm::vec3 &v) {
    const Impl::Record *record = impl_->find(id);
    if (record == nullptr || record->type == PhysicsBodyType::Static || !finite(v)) {
        return false;
    }
    impl_->bodyInterface().SetAngularVelocity(Impl::joltId(id), toJolt(v));
    return true;
}

bool PhysicsWorld::addImpulse(PhysicsBodyId id, const glm::vec3 &impulse) {
    const Impl::Record *record = impl_->find(id);
    if (record == nullptr || record->type != PhysicsBodyType::Dynamic || !finite(impulse)) {
        return false;
    }
    impl_->bodyInterface().AddImpulse(Impl::joltId(id), toJolt(impulse));
    return true;
}

bool PhysicsWorld::addForce(PhysicsBodyId id, const glm::vec3 &force) {
    const Impl::Record *record = impl_->find(id);
    if (record == nullptr || record->type != PhysicsBodyType::Dynamic || !finite(force)) {
        return false;
    }
    impl_->bodyInterface().AddForce(Impl::joltId(id), toJolt(force));
    return true;
}

bool PhysicsWorld::moveKinematic(PhysicsBodyId id, const glm::vec3 &target, const glm::quat &rotation, float dt) {
    const Impl::Record *record = impl_->find(id);
    if (record == nullptr || record->type != PhysicsBodyType::Kinematic || !finite(target) || !finite(rotation) || glm::length(rotation) < 1e-6f ||
        !std::isfinite(dt) || dt <= 0.0f) {
        return false;
    }
    impl_->bodyInterface().MoveKinematic(Impl::joltId(id), JPH::RVec3(target.x, target.y, target.z), toJolt(rotation), dt);
    return true;
}

bool PhysicsWorld::setLayer(PhysicsBodyId id, std::string_view layer) {
    Impl &impl = *impl_;
    Impl::Record *record = nullptr;
    if (const auto it = impl.bodies.find(id.value); it != impl.bodies.end()) {
        record = &it->second;
    }
    const int index = impl.layerByName(layer);
    if (record == nullptr || index < 0 || impl.layers[static_cast<size_t>(index)].isStatic != (record->type == PhysicsBodyType::Static)) {
        return false;
    }
    impl.bodyInterface().SetObjectLayer(Impl::joltId(id), static_cast<JPH::ObjectLayer>(index));
    if (record->type != PhysicsBodyType::Static) {
        impl.bodyInterface().ActivateBody(Impl::joltId(id)); // a sleeping body would not notice that what it rests on is gone
    }
    record->layer = static_cast<uint8_t>(index);
    return true;
}

std::optional<PhysicsHit> PhysicsWorld::raycast(const glm::vec3 &origin, const glm::vec3 &direction, float maxDistance, const PhysicsQueryFilter &filter) const {
    STOK_PROFILE_ZONE("PhysicsWorld::raycast");
    const Impl &impl = *impl_;
    if (!Impl::validRay(origin, direction, maxDistance)) {
        return std::nullopt;
    }
    ++impl.stats.queries;
    const glm::vec3 dir = glm::normalize(direction);
    const JPH::RRayCast ray(JPH::RVec3(origin.x, origin.y, origin.z), toJolt(dir * maxDistance));
    JPH::RayCastResult result;
    const bool hit = impl.system->GetNarrowPhaseQuery().CastRay(ray, result, {}, Impl::MaskFilter(filter.layerMask), Impl::IgnoreFilter(filter.ignore.value));
    if (!hit) {
        return std::nullopt;
    }
    ++impl.stats.queryHits;
    const float distance = result.mFraction * maxDistance;
    return impl.makeHit(result.mBodyID, result.mSubShapeID2, origin + dir * distance, distance, -dir);
}

std::vector<PhysicsHit> PhysicsWorld::raycastAll(const glm::vec3 &origin, const glm::vec3 &direction, float maxDistance, const PhysicsQueryFilter &filter, size_t maxHits) const {
    STOK_PROFILE_ZONE("PhysicsWorld::raycastAll");
    const Impl &impl = *impl_;
    std::vector<PhysicsHit> hits;
    if (!Impl::validRay(origin, direction, maxDistance) || maxHits == 0) {
        return hits;
    }
    ++impl.stats.queries;
    const glm::vec3 dir = glm::normalize(direction);
    const JPH::RRayCast ray(JPH::RVec3(origin.x, origin.y, origin.z), toJolt(dir * maxDistance));
    JPH::RayCastSettings settings;
    settings.mBackFaceModeTriangles = JPH::EBackFaceMode::IgnoreBackFaces;
    settings.mBackFaceModeConvex = JPH::EBackFaceMode::IgnoreBackFaces;
    JPH::AllHitCollisionCollector<JPH::CastRayCollector> collector;
    impl.system->GetNarrowPhaseQuery().CastRay(ray, settings, collector, {}, Impl::MaskFilter(filter.layerMask), Impl::IgnoreFilter(filter.ignore.value));
    collector.Sort();
    std::set<uint32_t> seen;
    for (const JPH::RayCastResult &r : collector.mHits) {
        if (hits.size() >= maxHits) {
            break;
        }
        if (seen.insert(r.mBodyID.GetIndexAndSequenceNumber()).second) { // a body with several shapes counts once, at its closest
            const float distance = r.mFraction * maxDistance;
            hits.push_back(impl.makeHit(r.mBodyID, r.mSubShapeID2, origin + dir * distance, distance, -dir));
        }
    }
    impl.stats.queryHits += static_cast<int64_t>(hits.size());
    return hits;
}

std::optional<PhysicsHit> PhysicsWorld::sphereCast(const glm::vec3 &origin, float radius, const glm::vec3 &direction, float maxDistance, const PhysicsQueryFilter &filter) const {
    STOK_PROFILE_ZONE("PhysicsWorld::sphereCast");
    const Impl &impl = *impl_;
    if (!Impl::validRay(origin, direction, maxDistance) || !std::isfinite(radius) || radius <= 0.0f) {
        return std::nullopt;
    }
    ++impl.stats.queries;
    const glm::vec3 dir = glm::normalize(direction);
    JPH::RefConst<JPH::Shape> sphere = JPH::SphereShapeSettings(radius).Create().Get();
    const JPH::RShapeCast cast = JPH::RShapeCast::sFromWorldTransform(sphere, JPH::Vec3::sReplicate(1.0f), JPH::RMat44::sTranslation(JPH::RVec3(origin.x, origin.y, origin.z)),
                                                                      toJolt(dir * maxDistance));
    JPH::ShapeCastSettings settings;
    settings.mReturnDeepestPoint = false;
    JPH::ClosestHitCollisionCollector<JPH::CastShapeCollector> collector;
    impl.system->GetNarrowPhaseQuery().CastShape(cast, settings, JPH::RVec3(origin.x, origin.y, origin.z), collector, {}, Impl::MaskFilter(filter.layerMask),
                                                 Impl::IgnoreFilter(filter.ignore.value));
    if (!collector.HadHit()) {
        return std::nullopt;
    }
    ++impl.stats.queryHits;
    const JPH::ShapeCastResult &r = collector.mHit;
    const float distance = r.mFraction * maxDistance;
    const glm::vec3 point = origin + fromJolt(r.mContactPointOn2);
    PhysicsHit hit = impl.makeHit(r.mBodyID2, r.mSubShapeID2, point, distance, -dir);
    const glm::vec3 axis = fromJolt(r.mPenetrationAxis);
    if (glm::dot(axis, axis) > 1e-12f) {
        hit.normal = -glm::normalize(axis); // the penetration axis points from the sphere into the body
    }
    return hit;
}

namespace {

std::vector<PhysicsBodyId> overlapShape(const JPH::PhysicsSystem &system, const JPH::Shape *shape, const JPH::RMat44 &transform, const JPH::ObjectLayerFilter &layers, const JPH::BodyFilter &bodies) {
    JPH::CollideShapeSettings settings;
    JPH::AllHitCollisionCollector<JPH::CollideShapeCollector> collector;
    system.GetNarrowPhaseQuery().CollideShape(shape, JPH::Vec3::sReplicate(1.0f), transform, settings, JPH::RVec3::sZero(), collector, {}, layers, bodies);
    std::set<uint32_t> unique;
    for (const JPH::CollideShapeResult &r : collector.mHits) {
        unique.insert(r.mBodyID2.GetIndexAndSequenceNumber());
    }
    std::vector<PhysicsBodyId> out;
    for (const uint32_t value : unique) {
        out.push_back(PhysicsBodyId{value});
    }
    return out;
}

} // namespace

CameraProbe PhysicsWorld::cameraProbe(const PhysicsQueryFilter &filter) const {
    return [this, filter](const glm::vec3 &origin, const glm::vec3 &direction, float maxDistance, float radius) -> std::optional<float> {
        const std::optional<PhysicsHit> hit = sphereCast(origin, radius, direction, maxDistance, filter);
        return hit ? std::optional<float>(hit->distance) : std::nullopt;
    };
}

std::vector<PhysicsBodyId> PhysicsWorld::overlapSphere(const glm::vec3 &center, float radius, const PhysicsQueryFilter &filter) const {
    STOK_PROFILE_ZONE("PhysicsWorld::overlapSphere");
    if (!finite(center) || !std::isfinite(radius) || radius <= 0.0f) {
        return {};
    }
    ++impl_->stats.queries;
    JPH::RefConst<JPH::Shape> sphere = JPH::SphereShapeSettings(radius).Create().Get();
    std::vector<PhysicsBodyId> out = overlapShape(*impl_->system, sphere, JPH::RMat44::sTranslation(JPH::RVec3(center.x, center.y, center.z)), Impl::MaskFilter(filter.layerMask), Impl::IgnoreFilter(filter.ignore.value));
    impl_->stats.queryHits += static_cast<int64_t>(out.size());
    return out;
}

std::vector<PhysicsBodyId> PhysicsWorld::overlapBox(const glm::vec3 &center, const glm::vec3 &half, const glm::quat &rotation, const PhysicsQueryFilter &filter) const {
    STOK_PROFILE_ZONE("PhysicsWorld::overlapBox");
    if (!finite(center) || !finite(half) || half.x <= 0.0f || half.y <= 0.0f || half.z <= 0.0f || !finite(rotation) || glm::length(rotation) < 1e-6f) {
        return {};
    }
    ++impl_->stats.queries;
    const float convex = std::min(JPH::cDefaultConvexRadius, std::min({half.x, half.y, half.z}));
    JPH::RefConst<JPH::Shape> box = JPH::BoxShapeSettings(toJolt(half), convex).Create().Get();
    std::vector<PhysicsBodyId> out = overlapShape(*impl_->system, box, JPH::RMat44::sRotationTranslation(toJolt(rotation), JPH::RVec3(center.x, center.y, center.z)), Impl::MaskFilter(filter.layerMask), Impl::IgnoreFilter(filter.ignore.value));
    impl_->stats.queryHits += static_cast<int64_t>(out.size());
    return out;
}

std::optional<uint32_t> PhysicsWorld::layerMask(const std::vector<std::string> &names) const {
    uint32_t mask = 0;
    for (const std::string &name : names) {
        const int index = impl_->layerByName(name);
        if (index < 0) {
            return std::nullopt;
        }
        mask |= 1u << index;
    }
    return mask;
}

int PhysicsWorld::surfaceCount() const { return static_cast<int>(impl_->surfaces.size()); }

std::optional<uint32_t> PhysicsWorld::surfaceIndex(std::string_view name) const {
    for (size_t i = 0; i < impl_->surfaces.size(); ++i) {
        if (impl_->surfaces[i] == name) {
            return static_cast<uint32_t>(i);
        }
    }
    return std::nullopt;
}

std::string PhysicsWorld::surfaceName(uint32_t index) const { return index < impl_->surfaces.size() ? impl_->surfaces[index] : std::string(); }

uint32_t PhysicsWorld::surface(PhysicsBodyId id) const {
    const Impl::Record *record = impl_->find(id);
    return record ? record->surface : 0;
}

bool PhysicsWorld::setSurface(PhysicsBodyId id, std::string_view name) {
    const auto it = impl_->bodies.find(id.value);
    const std::optional<uint32_t> index = surfaceIndex(name);
    if (it == impl_->bodies.end() || !index) {
        return false;
    }
    it->second.surface = static_cast<uint8_t>(*index);
    return true;
}

int PhysicsWorld::layerCount() const { return static_cast<int>(impl_->layers.size()); }

std::optional<int> PhysicsWorld::layerIndex(std::string_view name) const {
    const int index = impl_->layerByName(name);
    return index >= 0 ? std::optional<int>(index) : std::nullopt;
}

bool PhysicsWorld::layersCollide(std::string_view a, std::string_view b) const {
    const int i = impl_->layerByName(a), j = impl_->layerByName(b);
    return i >= 0 && j >= 0 && (impl_->layers[static_cast<size_t>(i)].collides >> j & 1u) != 0;
}

PhysicsRagdollId PhysicsWorld::createRagdoll(const PhysicsRagdollDesc &desc, std::string *error) {
    STOK_PROFILE_ZONE("PhysicsWorld::createRagdoll");
    Impl &impl = *impl_;
    auto fail = [&](const std::string &message) {
        if (error != nullptr) {
            *error = message;
        }
        return PhysicsRagdollId{};
    };
    if (desc.bodies.empty()) {
        return fail("ragdoll: no bodies");
    }
    if (!std::isfinite(desc.friction) || desc.friction < 0.0f || !std::isfinite(desc.jointFriction) || desc.jointFriction < 0.0f ||
        !std::isfinite(desc.driveTorque) || desc.driveTorque < 0.0f) {
        return fail("ragdoll: friction, jointFriction and driveTorque must be finite and >= 0");
    }
    const int layer = impl.layerByName(desc.layer.empty() ? "dynamic" : desc.layer);
    if (layer < 0 || impl.layers[static_cast<size_t>(layer)].isStatic) {
        return fail("ragdoll: unknown or static layer \"" + desc.layer + "\"");
    }
    int roots = 0;
    for (size_t i = 0; i < desc.bodies.size(); ++i) {
        const PhysicsRagdollBody &b = desc.bodies[i];
        const std::string who = "ragdoll: body " + std::to_string(i) + ": ";
        if (b.parent < 0) {
            ++roots;
        } else if (static_cast<size_t>(b.parent) >= i) {
            return fail(who + "the parent must come before the body");
        }
        if (!finite(b.position) || !finite(b.rotation) || !finite(b.joint) || !std::isfinite(b.radius) || !std::isfinite(b.halfHeight) ||
            !std::isfinite(b.mass) || !std::isfinite(b.swingDegrees) || !std::isfinite(b.twistMinDegrees) || !std::isfinite(b.twistMaxDegrees)) {
            return fail(who + "non-finite value");
        }
        if (b.radius <= 0.0f || b.halfHeight < 0.0f || b.mass < 0.0f) {
            return fail(who + "radius must be > 0, halfHeight and mass >= 0");
        }
        if (b.swingDegrees < 0.0f || b.swingDegrees > 180.0f || b.twistMinDegrees < -180.0f || b.twistMaxDegrees > 180.0f || b.twistMinDegrees > b.twistMaxDegrees) {
            return fail(who + "swing must be in [0, 180] and the twist range inside [-180, 180] with min <= max");
        }
    }
    if (roots != 1 || desc.bodies.front().parent >= 0) {
        return fail("ragdoll: exactly one root body, and it must be the first");
    }

    constexpr float DEG = 0.017453292519943295f;
    JPH::Ref<JPH::RagdollSettings> settings = new JPH::RagdollSettings();
    JPH::Ref<JPH::Skeleton> skeleton = new JPH::Skeleton();
    for (size_t i = 0; i < desc.bodies.size(); ++i) {
        skeleton->AddJoint("b" + std::to_string(i), desc.bodies[i].parent);
    }
    settings->mSkeleton = skeleton;
    settings->mParts.resize(desc.bodies.size());
    for (size_t i = 0; i < desc.bodies.size(); ++i) {
        const PhysicsRagdollBody &b = desc.bodies[i];
        JPH::RefConst<JPH::Shape> shape;
        const auto result = b.halfHeight > 0.0f ? JPH::CapsuleShapeSettings(b.halfHeight, b.radius).Create() : JPH::SphereShapeSettings(b.radius).Create();
        if (result.HasError()) {
            return fail(std::string("ragdoll: cannot build a shape: ") + result.GetError().c_str());
        }
        shape = result.Get();
        JPH::RagdollSettings::Part &part = settings->mParts[i];
        part.SetShape(shape);
        part.mPosition = toJolt(b.position);
        part.mRotation = toJolt(b.rotation);
        part.mMotionType = JPH::EMotionType::Dynamic;
        part.mObjectLayer = static_cast<JPH::ObjectLayer>(layer);
        part.mFriction = desc.friction;
        part.mAllowSleeping = true;
        if (b.mass > 0.0f) {
            part.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
            part.mMassPropertiesOverride.mMass = b.mass;
        }
        if (b.parent >= 0) {
            JPH::Ref<JPH::SwingTwistConstraintSettings> joint = new JPH::SwingTwistConstraintSettings();
            const glm::vec3 twist = b.rotation * glm::vec3(0.0f, 1.0f, 0.0f);
            const glm::vec3 plane = b.rotation * glm::vec3(1.0f, 0.0f, 0.0f);
            joint->mSpace = JPH::EConstraintSpace::WorldSpace;
            joint->mPosition1 = joint->mPosition2 = toJolt(b.joint);
            joint->mTwistAxis1 = joint->mTwistAxis2 = toJolt(twist);
            joint->mPlaneAxis1 = joint->mPlaneAxis2 = toJolt(plane);
            joint->mSwingType = JPH::ESwingType::Cone;
            joint->mNormalHalfConeAngle = joint->mPlaneHalfConeAngle = b.swingDegrees * DEG;
            joint->mTwistMinAngle = b.twistMinDegrees * DEG;
            joint->mTwistMaxAngle = b.twistMaxDegrees * DEG;
            joint->mMaxFrictionTorque = desc.jointFriction;
            joint->mSwingMotorSettings = JPH::MotorSettings(6.0f, 1.0f, 0.0f, desc.driveTorque);
            joint->mTwistMotorSettings = JPH::MotorSettings(6.0f, 1.0f, 0.0f, desc.driveTorque);
            part.mToParent = joint;
        }
    }
    settings->Stabilize();
    settings->CalculateConstraintPriorities();
    settings->DisableParentChildCollisions();
    settings->CalculateBodyIndexToConstraintIndex();
    settings->CalculateConstraintIndexToBodyIdxPair();

    JPH::Ref<JPH::Ragdoll> ragdoll = settings->CreateRagdoll(impl.nextRagdollGroup, desc.userData, impl.system.get());
    if (ragdoll == nullptr) {
        return fail("ragdoll: the world is full (maxBodies " + std::to_string(impl.system->GetMaxBodies()) + ")");
    }
    ++impl.nextRagdollGroup;
    ragdoll->AddToPhysicsSystem(JPH::EActivation::Activate);

    Impl::RagdollRecord record;
    record.ragdoll = ragdoll;
    record.driveTorque = desc.driveTorque;
    for (size_t i = 0; i < desc.bodies.size(); ++i) {
        const PhysicsBodyId id{ragdoll->GetBodyID(static_cast<int>(i)).GetIndexAndSequenceNumber()};
        record.bodies.push_back(id);
        record.parents.push_back(desc.bodies[i].parent);
        const PhysicsRagdollBody &b = desc.bodies[i];
        impl.bodies[id.value] = {PhysicsShapeDesc::capsule(b.radius, b.halfHeight), PhysicsBodyType::Dynamic, static_cast<uint8_t>(layer), 0, desc.userData, false, false, true};
    }
    const PhysicsRagdollId out{impl.nextRagdoll++};
    impl.ragdolls[out.value] = std::move(record);
    ++impl.stats.ragdollsCreated;
    STOK_LOG_INFO(PhysicsLog, "ragdoll {} created: {} bodies", out.value, desc.bodies.size());
    return out;
}

bool PhysicsWorld::destroyRagdoll(PhysicsRagdollId id) {
    Impl &impl = *impl_;
    const auto it = impl.ragdolls.find(id.value);
    if (it == impl.ragdolls.end()) {
        return false;
    }
    impl.dropRagdoll(it->second);
    impl.ragdolls.erase(it);
    return true;
}

bool PhysicsWorld::ragdollAlive(PhysicsRagdollId id) const { return impl_->ragdolls.count(id.value) != 0; }

std::vector<PhysicsBodyId> PhysicsWorld::ragdollBodies(PhysicsRagdollId id) const {
    const auto it = impl_->ragdolls.find(id.value);
    return it == impl_->ragdolls.end() ? std::vector<PhysicsBodyId>{} : it->second.bodies;
}

bool PhysicsWorld::addRagdollImpulse(PhysicsRagdollId id, const glm::vec3 &impulse) {
    const auto it = impl_->ragdolls.find(id.value);
    if (it == impl_->ragdolls.end() || !finite(impulse)) {
        return false;
    }
    it->second.ragdoll->AddImpulse(toJolt(impulse));
    return true;
}

bool PhysicsWorld::setRagdollVelocity(PhysicsRagdollId id, const glm::vec3 &velocity) {
    const auto it = impl_->ragdolls.find(id.value);
    if (it == impl_->ragdolls.end() || !finite(velocity)) {
        return false;
    }
    it->second.ragdoll->SetLinearAndAngularVelocity(toJolt(velocity), JPH::Vec3::sZero());
    return true;
}

bool PhysicsWorld::driveRagdoll(PhysicsRagdollId id, float strength, std::span<const glm::quat> targetRotations) {
    const auto it = impl_->ragdolls.find(id.value);
    if (it == impl_->ragdolls.end() || !std::isfinite(strength) || targetRotations.size() != it->second.bodies.size()) {
        return false;
    }
    for (const glm::quat &q : targetRotations) {
        if (!finite(q)) {
            return false;
        }
    }
    JPH::Ragdoll &ragdoll = *it->second.ragdoll;
    const float s = std::clamp(strength, 0.0f, 1.0f);
    const int count = static_cast<int>(ragdoll.GetConstraintCount());
    for (int c = 0; c < count; ++c) {
        auto *joint = static_cast<JPH::SwingTwistConstraint *>(ragdoll.GetConstraint(c));
        if (s <= 0.0f) {
            joint->SetSwingMotorState(JPH::EMotorState::Off);
            joint->SetTwistMotorState(JPH::EMotorState::Off);
            continue;
        }
        joint->GetSwingMotorSettings().SetTorqueLimit(it->second.driveTorque * s);
        joint->GetTwistMotorSettings().SetTorqueLimit(it->second.driveTorque * s);
        const size_t child = static_cast<size_t>(c) + 1;
        const glm::quat q1 = glm::normalize(targetRotations[static_cast<size_t>(it->second.parents[child])]);
        const glm::quat q2 = glm::normalize(targetRotations[child]);
        joint->SetSwingMotorState(JPH::EMotorState::Position);
        joint->SetTwistMotorState(JPH::EMotorState::Position);
        joint->SetTargetOrientationBS(toJolt(glm::conjugate(q1) * q2));
    }
    return true;
}

PhysicsStats PhysicsWorld::stats() const {
    PhysicsStats out = impl_->stats;
    out.ragdolls = static_cast<int64_t>(impl_->ragdolls.size());
    for (const auto &entry : impl_->ragdolls) {
        out.ragdollBodies += static_cast<int64_t>(entry.second.bodies.size());
    }
    out.bodies = static_cast<int64_t>(impl_->bodies.size());
    out.activeBodies = static_cast<int64_t>(impl_->system->GetNumActiveBodies(JPH::EBodyType::RigidBody));
    return out;
}

void PhysicsWorld::reportStats(FrameStats &frameStats) const {
    const PhysicsStats s = stats();
    frameStats.setCounter("physics.bodies", s.bodies);
    frameStats.setCounter("physics.activeBodies", s.activeBodies);
    frameStats.setCounter("physics.steps", s.steps);
    frameStats.setCounter("physics.bodiesCreated", s.bodiesCreated);
    frameStats.setCounter("physics.bodiesDestroyed", s.bodiesDestroyed);
    frameStats.setCounter("physics.updateErrors", s.updateErrors);
    frameStats.setCounter("physics.queries", s.queries);
    frameStats.setCounter("physics.queryHits", s.queryHits);
    frameStats.setCounter("physics.contactBegins", s.contactBegins);
    frameStats.setCounter("physics.contactEnds", s.contactEnds);
    frameStats.setCounter("physics.contactEvents", s.lastStepEvents);
    frameStats.setCounter("physics.touchingPairs", static_cast<int64_t>(impl_->contacts.pairs.size()));
    frameStats.setCounter("physics.characters", s.characters);
    frameStats.setCounter("physics.characterUpdates", s.characterUpdates);
    frameStats.setCounter("physics.ragdolls", s.ragdolls);
    frameStats.setCounter("physics.ragdoll_bodies", s.ragdollBodies);
    frameStats.setCounter("physics.stepMicros", static_cast<int64_t>(s.lastStepMs * 1000.0));
    frameStats.setCounter("physics.totalStepMillis", static_cast<int64_t>(s.totalStepMs));
}

void PhysicsWorld::debugDraw(DebugDraw &draw, DebugDepth depth) const {
    STOK_PROFILE_ZONE("PhysicsWorld::debugDraw");
    for (const auto &[value, record] : impl_->bodies) {
        const PhysicsBodyId id{value};
        const glm::vec3 p = position(id);
        const glm::quat q = rotation(id);
        glm::vec4 color(0.55f, 0.55f, 0.55f, 1.0f);
        if (record.type == PhysicsBodyType::Kinematic) {
            color = {1.0f, 0.85f, 0.2f, 1.0f};
        } else if (record.type == PhysicsBodyType::Dynamic) {
            color = awake(id) ? glm::vec4(0.2f, 0.9f, 0.3f, 1.0f) : glm::vec4(0.3f, 0.5f, 1.0f, 1.0f);
        }
        switch (record.shape.kind) {
        case PhysicsShapeKind::Box: draw.obb(p, record.shape.halfExtents, q, color, 0.0f, depth); break;
        case PhysicsShapeKind::Sphere: draw.sphere(p, record.shape.radius, color, 16, 0.0f, depth); break;
        case PhysicsShapeKind::Capsule: {
            const glm::vec3 up = q * glm::vec3(0, record.shape.halfHeight, 0);
            draw.capsule(p - up, p + up, record.shape.radius, color, 16, 0.0f, depth);
            break;
        }
        }
    }
}

} // namespace stok
