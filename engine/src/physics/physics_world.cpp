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
#include <Jolt/Physics/Collision/ObjectLayer.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/PhysicsSettings.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/RegisterTypes.h>

#include <algorithm>
#include <chrono>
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
        uint64_t userData = 0;
    };
    std::unordered_map<uint32_t, Record> bodies;
    PhysicsStats stats;

    ~Impl() {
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
    const std::string layerName = !desc.layer.empty() ? desc.layer : (desc.type == PhysicsBodyType::Static ? "static" : "dynamic");
    const int layer = impl.layerByName(layerName);
    if (layer < 0) {
        return fail("body: unknown layer \"" + layerName + "\"");
    }
    const bool isStaticType = desc.type == PhysicsBodyType::Static;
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
    impl.bodies[out.value] = {desc.shape, desc.type, static_cast<uint8_t>(layer), desc.userData};
    ++impl.stats.bodiesCreated;
    return out;
}

bool PhysicsWorld::destroyBody(PhysicsBodyId id) {
    Impl &impl = *impl_;
    if (impl.find(id) == nullptr) {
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
    return true;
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

int PhysicsWorld::layerCount() const { return static_cast<int>(impl_->layers.size()); }

std::optional<int> PhysicsWorld::layerIndex(std::string_view name) const {
    const int index = impl_->layerByName(name);
    return index >= 0 ? std::optional<int>(index) : std::nullopt;
}

bool PhysicsWorld::layersCollide(std::string_view a, std::string_view b) const {
    const int i = impl_->layerByName(a), j = impl_->layerByName(b);
    return i >= 0 && j >= 0 && (impl_->layers[static_cast<size_t>(i)].collides >> j & 1u) != 0;
}

PhysicsStats PhysicsWorld::stats() const {
    PhysicsStats out = impl_->stats;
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
