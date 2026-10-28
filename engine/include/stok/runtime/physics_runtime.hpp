#pragma once

#include "stok/core/export.hpp"
#include "stok/physics/physics_world.hpp"
#include "stok/scene/components.hpp"
#include "stok/scene/world.hpp"

#include <memory>
#include <optional>
#include <string>
#include <unordered_map>

// The glue between the world and the physics world (Task 9.1, decision 067). Entities with a Collider (and maybe a RigidBody, components.hpp)
// get a body; the simulation runs in Stage::Physics with the fixed tick.
//
//   stok::PhysicsRuntime physics(world);
//   physics.install();     // PreSimulation "physics_create", Physics "physics_step"
//
// physics_create (PreSimulation): makes a body for every Collider that has none, destroys the body of every entity that lost its Collider or
// died. The body starts at the entity's pose (position and rotation; the entity's scale sizes the shape).
// physics_step: pushes kinematic entities' poses into their bodies (moveKinematic, so they push dynamic bodies), steps the world by the tick,
// writes the pose of every awake dynamic body into the entity's Transform (local, also under a parent), and publishes the trigger events.
//
// Trigger events: when a body enters / leaves a Collider with `trigger` set whose enterEvent / exitEvent is not empty, a PhysicsTriggerEvent is
// published on the world's event bus (the player forwards it as a GameEvent, since `runtime` does not know the game facade).
// Queries: raycast() sees the world as of the last step; hits come back as entities.

namespace stok {

class FrameStats;

struct PhysicsTriggerEvent {
    std::string name;            // the Collider's enterEvent / exitEvent
    Entity trigger = entt::null; // the entity with the trigger Collider
    Entity subject = entt::null; // the entity that entered or left
    bool enter = true;
};

struct PhysicsRayHit {
    Entity entity = entt::null; // entt::null for a body without an entity
    glm::vec3 point{0.0f};
    glm::vec3 normal{0.0f, 1.0f, 0.0f};
    float distance = 0.0f;
    std::string surface;
};

struct PhysicsRuntimeStats {
    int64_t bodiesCreated = 0;
    int64_t bodiesDestroyed = 0;
    int64_t poseWrites = 0; // dynamic bodies written to Transforms
    int64_t kinematicPushes = 0;
    int64_t triggerEvents = 0; // published
    int64_t raycasts = 0;
};

class STOK_API PhysicsRuntime {
  public:
    // `world` must outlive the runtime. A failed physics setup leaves the runtime inert (valid() is false, the systems do nothing).
    explicit PhysicsRuntime(World &world, const PhysicsConfig &config = {});
    ~PhysicsRuntime();
    PhysicsRuntime(const PhysicsRuntime &) = delete;
    PhysicsRuntime &operator=(const PhysicsRuntime &) = delete;

    bool valid() const { return physics_ != nullptr; }
    void install(); // once, before the first tick
    PhysicsWorld *physics() { return physics_.get(); }
    // The body of an entity's Collider/RigidBody (invalid if it has none); Task 13.3d.
    PhysicsBodyId bodyOf(Entity entity) const {
        const auto it = bodies_.find(static_cast<uint32_t>(entity));
        return it == bodies_.end() ? PhysicsBodyId{} : it->second.body;
    }

    // The two systems' bodies, public for tests.
    void createBodies();
    void step(double dt);

    // The closest solid hit (triggers are skipped) by the ray; `ignore` is left out. nullopt without a hit or without a physics world.
    std::optional<PhysicsRayHit> raycast(const glm::vec3 &origin, const glm::vec3 &direction, float maxDistance, Entity ignore = entt::null,
                                         PhysicsBodyId ignoreBody = {}); // ignoreBody: a body that is no entity body (a character)

    PhysicsRuntimeStats stats() const { return stats_; }
    // The physics world's counters (physics.*) plus physics.runtime.bodiesCreated, .bodiesDestroyed, .poseWrites, .kinematicPushes, .triggerEvents, .raycasts.
    void publishStats(FrameStats &out) const;

  private:
    struct Binding {
        PhysicsBodyId body;
        BodyKind kind = BodyKind::Static;
    };
    void destroyBody(Entity entity);

    World &world_;
    std::unique_ptr<PhysicsWorld> physics_;
    std::unordered_map<uint32_t, Binding> bodies_; // by entity id
    EventBus::Subscription destroyed_;
    uint32_t solidMask_ = 0xFFFFFFFFu;
    bool installed_ = false;
    PhysicsRuntimeStats stats_;
};

} // namespace stok
