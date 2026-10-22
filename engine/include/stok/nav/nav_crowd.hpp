#pragma once

#include "stok/core/export.hpp"
#include "stok/nav/nav_mesh.hpp"

#include <glm/glm.hpp>

#include <cstdint>
#include <memory>
#include <span>
#include <vector>

// Agents that walk to targets over a NavMesh (Task 7.11, decision 058). Depends on `core` (and nav_mesh) only: it does not move anything.
// The game owns the bodies. Each tick it tells the crowd where every agent really is (`setPosition`, from the character controller's
// `characterState`), calls `update(dt)`, then feeds `desiredVelocity(id)` into `PhysicsCharacterInput::velocity` and steps the physics. So walls,
// steps, slopes and moving platforms stay the character controller's business; the crowd only steers.
//
// Steering: follow the straight path corner by corner, slow down towards the final point, push away from other agents (separation), and repath
// when pushed off the path or when no progress was made for `stuckSeconds`. A target the start cannot reach (`Partial` path) is walked towards
// as close as possible and ends as `Unreachable`. Agents queueing at a crowded target end as `Arrived` once they are stuck close to it.
// Deterministic: no random numbers, agents are processed in slot order. Not thread-safe.

namespace stok {

class FrameStats;

struct NavAgentId {
    uint32_t index = 0xFFFFFFFFu;
    uint32_t generation = 0;
    bool valid() const { return index != 0xFFFFFFFFu; }
    friend bool operator==(NavAgentId a, NavAgentId b) { return a.index == b.index && a.generation == b.generation; }
};

struct NavAgentDesc {
    glm::vec3 position{0.0f}; // the feet
    float radius = 0.4f;
    float height = 1.8f;
    float maxSpeed = 3.5f; // m/s
};

struct NavCrowdConfig {
    int maxAgents = 128;
    float arriveRadius = 0.25f;     // planar distance to the end at which an agent has arrived
    float cornerReach = 0.2f;       // planar distance at which a path corner counts as passed
    float slowRadius = 1.0f;        // the agent slows down linearly inside this distance of the end
    float separationWeight = 1.0f;  // 0 = agents ignore each other
    float repathDistance = 1.0f;    // pushed further than this from the path: repath
    float stuckSeconds = 1.0f;      // no progress for this long: repath (or give up)
    int maxRepaths = 3;             // consecutive stuck repaths before the state is Stuck
    NavQuery query;                 // search extents for the path queries
};

enum class NavAgentState : uint8_t {
    Idle,        // no target
    Moving,
    Arrived,     // at the target
    Unreachable, // the target cannot be reached; the agent went as close as it could
    Stuck,       // gave up after repeated repaths without progress
    OffMesh,     // the agent or its target is not on the mesh
};
STOK_API const char *navAgentStateName(NavAgentState state);

struct NavCrowdStats {
    int64_t agents = 0;
    int64_t updates = 0;     // update() calls
    int64_t agentSteps = 0;  // moving agents processed
    int64_t repaths = 0;     // path queries made
    int64_t arrivals = 0;
    int64_t unreachable = 0;
    int64_t stuck = 0;
};

class STOK_API NavCrowd {
  public:
    // The mesh must outlive the crowd.
    static std::unique_ptr<NavCrowd> create(const NavMesh &mesh, const NavCrowdConfig &config, std::string *error);
    ~NavCrowd();
    NavCrowd(const NavCrowd &) = delete;
    NavCrowd &operator=(const NavCrowd &) = delete;

    NavAgentId addAgent(const NavAgentDesc &desc, std::string *error = nullptr);
    bool removeAgent(NavAgentId id);
    bool valid(NavAgentId id) const;

    // Tell the crowd where the agent really is (every tick, before update). Does not teleport anything.
    bool setPosition(NavAgentId id, const glm::vec3 &position);
    // Start walking to `target`: finds the path now and returns its status (Found, Partial, or off the mesh); the agent state follows from it.
    NavPathStatus setTarget(NavAgentId id, const glm::vec3 &target);
    bool stop(NavAgentId id); // back to Idle

    void update(float dt);

    // Wanted horizontal velocity (y = 0) for the character controller; zero unless the agent is Moving.
    glm::vec3 desiredVelocity(NavAgentId id) const;
    NavAgentState state(NavAgentId id) const; // Idle for an invalid id
    std::span<const glm::vec3> path(NavAgentId id) const;
    size_t agentCount() const;

    NavCrowdStats stats() const;
    void reportStats(FrameStats &frameStats) const;

  private:
    NavCrowd();
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace stok
