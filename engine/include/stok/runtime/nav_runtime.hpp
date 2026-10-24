#pragma once

#include "stok/core/export.hpp"
#include "stok/nav/nav_crowd.hpp"
#include "stok/nav/nav_mesh.hpp"
#include "stok/scene/components.hpp"
#include "stok/scene/world.hpp"

#include <cstdint>
#include <memory>
#include <unordered_map>

// Navigation in the world (Task 9.9, decision 075). The navmesh is built from the static box colliders (a Collider without a RigidBody, or with a
// Static one, that is not a trigger; a rotated box counts as its world bounding box) the first time an entity with NavAgent + CharacterController
// exists, and again when the static colliders change (a level load). A NavCrowd walks the agents: entities with NavAgent, CharacterController and
// Transform. The game asks through the NavAgent component (moveRequested + target, stopRequested); the system answers in the same component
// (velocity, state, pathStatus), and PlayerRuntime::move feeds `velocity` to the entity's character.
//
//   NavRuntime nav(world);
//   nav.install();   // Physics "nav_agents": before player_move, so install it between the physics runtime and the player runtime
//
// The mesh is rebuilt in memory only (no cache file yet: the Recast build of a level box set takes milliseconds); `buildMicros` is in the stats.
// Not thread-safe.

namespace stok {

class FrameStats;

struct NavRuntimeStats {
    int64_t meshBuilds = 0;
    int64_t agentsAdded = 0;
    int64_t agentsRemoved = 0;
    int64_t requests = 0; // moveRequested handled
    int64_t buildMicros = 0; // of the last build
    int64_t boxes = 0;       // static boxes of the last build
};

class STOK_API NavRuntime {
  public:
    explicit NavRuntime(World &world);
    ~NavRuntime();
    NavRuntime(const NavRuntime &) = delete;
    NavRuntime &operator=(const NavRuntime &) = delete;

    void install(); // once, before the first tick
    void update(double dt); // the system's body, public for tests

    // The mesh as built now (null before the first agent exists, or when the level has no walkable floor).
    const NavMesh *mesh() const { return mesh_.get(); }
    // Builds the mesh if there is none yet or the static colliders changed; the path query of the facade uses it.
    NavPath findPath(const glm::vec3 &from, const glm::vec3 &to);

    NavRuntimeStats stats() const { return stats_; }
    // nav.meshBuilds, nav.agents, nav.requests, nav.boxes, nav.buildMicros plus navcrowd.*
    void publishStats(FrameStats &out) const;

  private:
    void ensureMesh();

    World &world_;
    std::unique_ptr<NavMesh> mesh_;
    std::unique_ptr<NavCrowd> crowd_;
    uint64_t signature_ = 0;
    bool built_ = false;
    struct Agent {
        NavAgentId id;
        float createdSpeed = 1.0f;
    };
    std::unordered_map<uint32_t, Agent> agents_; // by entity id
    bool installed_ = false;
    NavRuntimeStats stats_;
};

} // namespace stok
