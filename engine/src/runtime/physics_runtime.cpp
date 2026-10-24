#include "stok/runtime/physics_runtime.hpp"

#include "stok/core/frame_stats.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"
#include "stok/scene/components.hpp"
#include "stok/scene/transform.hpp"

#include <algorithm>
#include <cmath>
#include <vector>

STOK_DEFINE_LOG_CATEGORY(PhysicsGlue, "physics.runtime")

namespace stok {

namespace {

uint32_t idOf(Entity entity) {
    return static_cast<uint32_t>(entt::to_integral(entity));
}

// The entity's pose in the world. A root reads its local Transform (up to date even before the first transform update); a child its world matrix.
Transform worldPose(const entt::registry &registry, Entity entity) {
    const Hierarchy *hierarchy = registry.try_get<Hierarchy>(entity);
    if (hierarchy && hierarchy->parent != entt::null) {
        if (const WorldTransform *wt = registry.try_get<WorldTransform>(entity); wt && wt->computed) {
            return fromMatrix(wt->world);
        }
    }
    const Transform *local = registry.try_get<Transform>(entity);
    return local ? *local : Transform{};
}

PhysicsBodyType bodyType(BodyKind kind) {
    switch (kind) {
    case BodyKind::Static:
        return PhysicsBodyType::Static;
    case BodyKind::Kinematic:
        return PhysicsBodyType::Kinematic;
    case BodyKind::Dynamic:
        break;
    }
    return PhysicsBodyType::Dynamic;
}

PhysicsShapeDesc shapeOf(const Collider &c, const glm::vec3 &scale) {
    const glm::vec3 s = glm::max(glm::abs(scale), glm::vec3(1e-4f));
    switch (c.shape) {
    case ColliderShape::Sphere:
        return PhysicsShapeDesc::sphere(c.radius * std::max({s.x, s.y, s.z}));
    case ColliderShape::Capsule:
        return PhysicsShapeDesc::capsule(c.radius * std::max(s.x, s.z), c.halfHeight * s.y);
    case ColliderShape::Box:
        break;
    }
    return PhysicsShapeDesc::box(c.halfExtents * s);
}

} // namespace

PhysicsRuntime::PhysicsRuntime(World &world, const PhysicsConfig &config) : world_(world) {
    std::string error;
    physics_ = PhysicsWorld::create(config, &error);
    if (!physics_) {
        STOK_LOG_ERROR(PhysicsGlue, "no physics world: {}", error);
        return;
    }
    if (const auto mask = physics_->layerMask({"static", "dynamic", "character"})) {
        solidMask_ = *mask;
    }
    destroyed_ = world.events().subscribe<EntityDestroyed>([this](const EntityDestroyed &event) { destroyBody(event.entity); });
}

PhysicsRuntime::~PhysicsRuntime() {
    destroyed_.reset();
}

void PhysicsRuntime::install() {
    if (installed_) {
        return;
    }
    installed_ = true;
    world_.addSystem(Stage::PreSimulation, "physics_create", [this](World &, const StageContext &) { createBodies(); });
    world_.addSystem(Stage::Physics, "physics_step", [this](World &, const StageContext &context) { step(context.dt); });
}

void PhysicsRuntime::destroyBody(Entity entity) {
    const auto it = bodies_.find(idOf(entity));
    if (it == bodies_.end()) {
        return;
    }
    if (physics_) {
        physics_->destroyBody(it->second.body);
    }
    bodies_.erase(it);
    ++stats_.bodiesDestroyed;
}

void PhysicsRuntime::createBodies() {
    if (!physics_) {
        return;
    }
    STOK_PROFILE_ZONE("PhysicsRuntime::createBodies");
    entt::registry &registry = world_.registry();
    // bodies of entities that lost their Collider
    std::vector<Entity> orphans;
    for (const auto &[id, binding] : bodies_) {
        const Entity entity = static_cast<Entity>(id);
        if (!registry.valid(entity) || !registry.all_of<Collider>(entity)) {
            orphans.push_back(entity);
        }
    }
    for (const Entity entity : orphans) {
        destroyBody(entity);
    }
    for (auto [entity, collider] : registry.view<Collider>().each()) {
        if (bodies_.contains(idOf(entity))) {
            continue;
        }
        const RigidBody *rigid = registry.try_get<RigidBody>(entity);
        const Transform pose = worldPose(registry, entity);
        PhysicsBodyDesc desc;
        desc.shape = shapeOf(collider, pose.scale);
        desc.type = rigid ? bodyType(rigid->kind) : (collider.trigger ? PhysicsBodyType::Kinematic : PhysicsBodyType::Static);
        desc.layer = collider.layer;
        if (desc.layer.empty() && collider.trigger && desc.type != PhysicsBodyType::Static) {
            desc.layer = "trigger";
        }
        desc.position = pose.position;
        desc.rotation = pose.rotation;
        if (rigid) {
            desc.mass = rigid->mass;
            desc.friction = rigid->friction;
            desc.restitution = rigid->restitution;
            desc.linearDamping = rigid->linearDamping;
            desc.angularDamping = rigid->angularDamping;
            desc.gravityFactor = rigid->gravityFactor;
        }
        desc.surface = collider.surface;
        desc.sensor = collider.trigger;
        desc.contactEvents = collider.contactEvents;
        desc.userData = idOf(entity);
        std::string error;
        const PhysicsBodyId body = physics_->createBody(desc, &error);
        if (!body.valid()) {
            STOK_LOG_ERROR(PhysicsGlue, "entity {}: no body: {}", idOf(entity), error);
            bodies_[idOf(entity)] = {body, BodyKind::Static}; // not tried again every tick; fix the collider and add it again
            continue;
        }
        bodies_[idOf(entity)] = {body, rigid ? rigid->kind : (collider.trigger ? BodyKind::Kinematic : BodyKind::Static)};
        ++stats_.bodiesCreated;
    }
}

void PhysicsRuntime::step(double dt) {
    if (!physics_) {
        return;
    }
    STOK_PROFILE_ZONE("PhysicsRuntime::step");
    entt::registry &registry = world_.registry();
    const float fdt = static_cast<float>(dt);
    for (const auto &[id, binding] : bodies_) {
        if (binding.kind != BodyKind::Kinematic || !binding.body.valid()) {
            continue;
        }
        const Entity entity = static_cast<Entity>(id);
        if (!registry.valid(entity)) {
            continue;
        }
        const Transform pose = worldPose(registry, entity);
        if (physics_->moveKinematic(binding.body, pose.position, pose.rotation, fdt)) {
            ++stats_.kinematicPushes;
        }
    }
    physics_->step(fdt);

    for (const auto &[id, binding] : bodies_) {
        if (binding.kind != BodyKind::Dynamic || !binding.body.valid() || !physics_->awake(binding.body)) {
            continue;
        }
        const Entity entity = static_cast<Entity>(id);
        Transform *local = registry.valid(entity) ? registry.try_get<Transform>(entity) : nullptr;
        if (!local) {
            continue;
        }
        const glm::vec3 position = physics_->position(binding.body);
        const glm::quat rotation = physics_->rotation(binding.body);
        const Hierarchy *hierarchy = registry.try_get<Hierarchy>(entity);
        const WorldTransform *parentWorld =
            hierarchy && hierarchy->parent != entt::null ? registry.try_get<WorldTransform>(hierarchy->parent) : nullptr;
        if (parentWorld) {
            const Transform inLocal = fromMatrix(glm::inverse(parentWorld->world) * toMatrix(Transform{position, rotation, glm::vec3(1.0f)}));
            local->position = inLocal.position;
            local->rotation = inLocal.rotation;
        } else {
            local->position = position;
            local->rotation = rotation;
        }
        ++stats_.poseWrites;
    }

    // collect first: a handler of a published event may create or destroy entities
    std::vector<PhysicsTriggerEvent> events;
    for (const PhysicsContactEvent &contact : physics_->contactEvents()) {
        if (!contact.sensor) {
            continue;
        }
        const Entity sensor = static_cast<Entity>(static_cast<uint32_t>(contact.userDataA));
        const Entity other = static_cast<Entity>(static_cast<uint32_t>(contact.userDataB));
        if (!registry.valid(sensor)) {
            continue;
        }
        const Collider *collider = registry.try_get<Collider>(sensor);
        const bool enter = contact.kind == PhysicsContactKind::Begin;
        if (!collider || (enter ? collider->enterEvent : collider->exitEvent).empty()) {
            continue;
        }
        events.push_back({enter ? collider->enterEvent : collider->exitEvent, sensor, registry.valid(other) ? other : Entity{entt::null}, enter});
    }
    for (const PhysicsTriggerEvent &event : events) {
        ++stats_.triggerEvents;
        world_.events().publish(event);
    }
}

std::optional<PhysicsRayHit> PhysicsRuntime::raycast(const glm::vec3 &origin, const glm::vec3 &direction, float maxDistance, Entity ignore, PhysicsBodyId ignoreBody) {
    if (!physics_) {
        return std::nullopt;
    }
    STOK_PROFILE_ZONE("PhysicsRuntime::raycast");
    ++stats_.raycasts;
    PhysicsQueryFilter filter;
    filter.layerMask = solidMask_;
    if (ignoreBody.valid()) {
        filter.ignore = ignoreBody;
    } else if (ignore != entt::null) {
        if (const auto it = bodies_.find(idOf(ignore)); it != bodies_.end()) {
            filter.ignore = it->second.body;
        }
    }
    const std::optional<PhysicsHit> hit = physics_->raycast(origin, direction, maxDistance, filter);
    if (!hit) {
        return std::nullopt;
    }
    PhysicsRayHit result;
    const Entity entity = static_cast<Entity>(static_cast<uint32_t>(hit->userData));
    result.entity = world_.valid(entity) ? entity : Entity{entt::null};
    result.point = hit->position;
    result.normal = hit->normal;
    result.distance = hit->distance;
    result.surface = physics_->surfaceName(hit->surface);
    return result;
}

void PhysicsRuntime::publishStats(FrameStats &out) const {
    if (physics_) {
        physics_->reportStats(out);
    }
    out.setCounter("physics.runtime.bodiesCreated", stats_.bodiesCreated);
    out.setCounter("physics.runtime.bodiesDestroyed", stats_.bodiesDestroyed);
    out.setCounter("physics.runtime.poseWrites", stats_.poseWrites);
    out.setCounter("physics.runtime.kinematicPushes", stats_.kinematicPushes);
    out.setCounter("physics.runtime.triggerEvents", stats_.triggerEvents);
    out.setCounter("physics.runtime.raycasts", stats_.raycasts);
}

} // namespace stok
