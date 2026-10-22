#include "stok/nav/nav_crowd.hpp"

#include "stok/core/frame_stats.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"

#include <algorithm>
#include <cmath>

namespace stok {

STOK_DECLARE_LOG_CATEGORY(NavLog) // defined in nav_mesh.cpp: one "nav" category for the module

namespace {

using glm::vec3;

constexpr float MIN_SPEED_FRACTION = 0.3f; // slowing down never goes below this part of maxSpeed, or an agent would crawl and never arrive
constexpr float QUEUE_DISTANCE = 1.5f;     // stuck this close to the end counts as arrived (a crowded target)
constexpr float PROGRESS_FRACTION = 0.3f;  // less than this part of maxSpeed * stuckSeconds covered in a window: no progress

float planarDistance(const vec3 &a, const vec3 &b) {
    const float dx = a.x - b.x;
    const float dz = a.z - b.z;
    return std::sqrt(dx * dx + dz * dz);
}

// distance in the xz plane from p to the segment a-b
float planarSegmentDistance(const vec3 &p, const vec3 &a, const vec3 &b) {
    const float abx = b.x - a.x;
    const float abz = b.z - a.z;
    const float len2 = abx * abx + abz * abz;
    float t = 0.0f;
    if (len2 > 1e-8f) {
        t = std::clamp(((p.x - a.x) * abx + (p.z - a.z) * abz) / len2, 0.0f, 1.0f);
    }
    const float dx = p.x - (a.x + abx * t);
    const float dz = p.z - (a.z + abz * t);
    return std::sqrt(dx * dx + dz * dz);
}

struct Agent {
    bool alive = false;
    uint32_t generation = 0;
    NavAgentDesc desc;
    vec3 position{0.0f};
    vec3 target{0.0f};
    NavAgentState state = NavAgentState::Idle;
    bool partial = false; // the current path ends at the closest reachable spot, not at the target
    std::vector<vec3> path;
    size_t corner = 0;
    vec3 velocity{0.0f};
    float windowTime = 0.0f; // stuck detection: time and start position of the current window
    vec3 windowStart{0.0f};
    int repaths = 0;         // consecutive stuck repaths
};

} // namespace

const char *navAgentStateName(NavAgentState state) {
    switch (state) {
    case NavAgentState::Idle: return "idle";
    case NavAgentState::Moving: return "moving";
    case NavAgentState::Arrived: return "arrived";
    case NavAgentState::Unreachable: return "unreachable";
    case NavAgentState::Stuck: return "stuck";
    case NavAgentState::OffMesh: return "off-mesh";
    }
    return "?";
}

struct NavCrowd::Impl {
    const NavMesh *mesh = nullptr;
    NavCrowdConfig config;
    std::vector<Agent> agents; // slots; a dead slot is reused first-come
    mutable NavCrowdStats stats;

    Agent *find(NavAgentId id) {
        if (!id.valid() || id.index >= agents.size()) {
            return nullptr;
        }
        Agent &a = agents[id.index];
        return a.alive && a.generation == id.generation ? &a : nullptr;
    }
    const Agent *find(NavAgentId id) const { return const_cast<Impl *>(this)->find(id); }

    // Finds a path from the agent's position to its target and sets the state from the result.
    void repath(Agent &a) {
        ++stats.repaths;
        const NavPath p = mesh->findPath(a.position, a.target, config.query);
        a.windowTime = 0.0f;
        a.windowStart = a.position;
        a.velocity = vec3(0.0f);
        switch (p.status) {
        case NavPathStatus::Found:
        case NavPathStatus::Partial:
            a.path = p.points;
            a.corner = a.path.size() > 1 ? 1 : 0;
            a.partial = p.status == NavPathStatus::Partial;
            a.state = NavAgentState::Moving;
            break;
        default:
            a.path.clear();
            a.corner = 0;
            a.state = NavAgentState::OffMesh;
            break;
        }
    }

    void finish(Agent &a, NavAgentState state) {
        a.state = state;
        a.velocity = vec3(0.0f);
        if (state == NavAgentState::Arrived) {
            ++stats.arrivals;
        } else if (state == NavAgentState::Unreachable) {
            ++stats.unreachable;
        } else if (state == NavAgentState::Stuck) {
            ++stats.stuck;
        }
    }

    vec3 separation(size_t self) const {
        const Agent &a = agents[self];
        vec3 push(0.0f);
        for (size_t j = 0; j < agents.size(); ++j) {
            const Agent &b = agents[j];
            if (j == self || !b.alive || std::fabs(a.position.y - b.position.y) > a.desc.height) {
                continue;
            }
            const float range = (a.desc.radius + b.desc.radius) * 1.5f;
            const float dx = a.position.x - b.position.x;
            const float dz = a.position.z - b.position.z;
            const float d = std::sqrt(dx * dx + dz * dz);
            if (d >= range) {
                continue;
            }
            const float strength = 1.0f - d / range;
            if (d > 1e-4f) {
                push += vec3(dx / d, 0.0f, dz / d) * strength;
            } else {
                push += vec3(self < j ? 1.0f : -1.0f, 0.0f, 0.0f) * strength; // exactly on top of each other: split by slot
            }
        }
        return push;
    }

    void step(size_t index, float dt) {
        Agent &a = agents[index];
        ++stats.agentSteps;

        // pushed away from the path
        if (a.path.size() >= 2) {
            float best = 1e9f;
            for (size_t i = 1; i < a.path.size(); ++i) {
                best = std::min(best, planarSegmentDistance(a.position, a.path[i - 1], a.path[i]));
            }
            if (best > config.repathDistance) {
                repath(a);
                if (a.state != NavAgentState::Moving) {
                    return;
                }
            }
        }

        const vec3 end = a.path.empty() ? a.target : a.path.back();
        const float endDistance = planarDistance(a.position, end);
        if (endDistance <= config.arriveRadius) {
            finish(a, a.partial ? NavAgentState::Unreachable : NavAgentState::Arrived);
            return;
        }

        // no progress: a crowded target counts as reached, anything else gets a new path or gives up
        a.windowTime += dt;
        if (a.windowTime >= config.stuckSeconds) {
            const float moved = planarDistance(a.position, a.windowStart);
            if (moved < PROGRESS_FRACTION * a.desc.maxSpeed * config.stuckSeconds) {
                if (endDistance < QUEUE_DISTANCE) {
                    finish(a, a.partial ? NavAgentState::Unreachable : NavAgentState::Arrived);
                    return;
                }
                if (++a.repaths > config.maxRepaths) {
                    finish(a, NavAgentState::Stuck);
                    STOK_LOG_WARN(NavLog, "agent {} is stuck at ({:.2f} {:.2f} {:.2f})", index, a.position.x, a.position.y, a.position.z);
                    return;
                }
                repath(a);
                if (a.state != NavAgentState::Moving) {
                    return;
                }
            } else {
                a.repaths = 0;
                a.windowTime = 0.0f;
                a.windowStart = a.position;
            }
        }

        while (a.corner + 1 < a.path.size() && planarDistance(a.position, a.path[a.corner]) < config.cornerReach) {
            ++a.corner;
        }
        const vec3 &goal = a.path[a.corner];
        const float goalDistance = planarDistance(a.position, goal);
        vec3 velocity(0.0f);
        if (goalDistance > 1e-4f) {
            const bool last = a.corner + 1 == a.path.size();
            float speed = a.desc.maxSpeed;
            if (last && config.slowRadius > 0.0f) {
                speed *= std::clamp(goalDistance / config.slowRadius, MIN_SPEED_FRACTION, 1.0f);
            }
            velocity = vec3(goal.x - a.position.x, 0.0f, goal.z - a.position.z) / goalDistance * speed;
        }
        velocity += separation(index) * a.desc.maxSpeed * config.separationWeight;
        const float length = std::sqrt(velocity.x * velocity.x + velocity.z * velocity.z);
        if (length > a.desc.maxSpeed) {
            velocity *= a.desc.maxSpeed / length;
        }
        a.velocity = velocity;
    }
};

NavCrowd::NavCrowd() = default;
NavCrowd::~NavCrowd() = default;

std::unique_ptr<NavCrowd> NavCrowd::create(const NavMesh &mesh, const NavCrowdConfig &config, std::string *error) {
    STOK_PROFILE_ZONE("NavCrowd::create");
    const auto fail = [&](const char *message) -> std::unique_ptr<NavCrowd> {
        if (error != nullptr) {
            *error = message;
        }
        return nullptr;
    };
    if (config.maxAgents < 1 || config.maxAgents > 100000) {
        return fail("NavCrowdConfig.maxAgents must be in 1..100000");
    }
    const auto positive = [](float v) { return std::isfinite(v) && v > 0.0f; };
    if (!positive(config.arriveRadius) || !positive(config.cornerReach) || !positive(config.repathDistance) || !positive(config.stuckSeconds) ||
        !std::isfinite(config.slowRadius) || config.slowRadius < 0.0f || !std::isfinite(config.separationWeight) || config.separationWeight < 0.0f ||
        config.maxRepaths < 0) {
        return fail("NavCrowdConfig has a non-positive or non-finite value");
    }
    std::unique_ptr<NavCrowd> crowd(new NavCrowd());
    crowd->impl_ = std::make_unique<Impl>();
    crowd->impl_->mesh = &mesh;
    crowd->impl_->config = config;
    return crowd;
}

NavAgentId NavCrowd::addAgent(const NavAgentDesc &desc, std::string *error) {
    const auto fail = [&](const char *message) {
        if (error != nullptr) {
            *error = message;
        }
        return NavAgentId{};
    };
    const bool finite = std::isfinite(desc.position.x) && std::isfinite(desc.position.y) && std::isfinite(desc.position.z);
    if (!finite || !(desc.radius > 0.0f) || !std::isfinite(desc.radius) || !(desc.height > 0.0f) || !std::isfinite(desc.height) ||
        !(desc.maxSpeed > 0.0f) || !std::isfinite(desc.maxSpeed)) {
        return fail("NavAgentDesc needs a finite position and a positive radius, height and maxSpeed");
    }
    auto &agents = impl_->agents;
    size_t slot = 0;
    while (slot < agents.size() && agents[slot].alive) {
        ++slot;
    }
    if (slot == agents.size()) {
        if (static_cast<int>(agents.size()) >= impl_->config.maxAgents) {
            return fail("the crowd is full (NavCrowdConfig.maxAgents)");
        }
        agents.emplace_back();
    }
    Agent &a = agents[slot];
    const uint32_t generation = a.generation + 1;
    a = Agent{};
    a.alive = true;
    a.generation = generation;
    a.desc = desc;
    a.position = desc.position;
    return {static_cast<uint32_t>(slot), generation};
}

bool NavCrowd::removeAgent(NavAgentId id) {
    Agent *a = impl_->find(id);
    if (a == nullptr) {
        return false;
    }
    a->alive = false;
    a->path.clear();
    return true;
}

bool NavCrowd::valid(NavAgentId id) const { return impl_->find(id) != nullptr; }

bool NavCrowd::setPosition(NavAgentId id, const vec3 &position) {
    Agent *a = impl_->find(id);
    if (a == nullptr || !std::isfinite(position.x) || !std::isfinite(position.y) || !std::isfinite(position.z)) {
        return false;
    }
    a->position = position;
    return true;
}

NavPathStatus NavCrowd::setTarget(NavAgentId id, const vec3 &target) {
    Agent *a = impl_->find(id);
    if (a == nullptr || !std::isfinite(target.x) || !std::isfinite(target.y) || !std::isfinite(target.z)) {
        return NavPathStatus::Failed;
    }
    a->target = target;
    a->repaths = 0;
    impl_->repath(*a);
    switch (a->state) {
    case NavAgentState::Moving: return a->partial ? NavPathStatus::Partial : NavPathStatus::Found;
    default: return NavPathStatus::StartOffMesh;
    }
}

bool NavCrowd::stop(NavAgentId id) {
    Agent *a = impl_->find(id);
    if (a == nullptr) {
        return false;
    }
    a->state = NavAgentState::Idle;
    a->path.clear();
    a->velocity = vec3(0.0f);
    return true;
}

void NavCrowd::update(float dt) {
    STOK_PROFILE_ZONE("NavCrowd::update");
    ++impl_->stats.updates;
    if (!(dt > 0.0f) || !std::isfinite(dt)) {
        return;
    }
    for (size_t i = 0; i < impl_->agents.size(); ++i) {
        if (impl_->agents[i].alive && impl_->agents[i].state == NavAgentState::Moving) {
            impl_->step(i, dt);
        }
    }
}

vec3 NavCrowd::desiredVelocity(NavAgentId id) const {
    const Agent *a = impl_->find(id);
    return a != nullptr && a->state == NavAgentState::Moving ? a->velocity : vec3(0.0f);
}

NavAgentState NavCrowd::state(NavAgentId id) const {
    const Agent *a = impl_->find(id);
    return a != nullptr ? a->state : NavAgentState::Idle;
}

std::span<const vec3> NavCrowd::path(NavAgentId id) const {
    const Agent *a = impl_->find(id);
    return a != nullptr ? std::span<const vec3>(a->path) : std::span<const vec3>();
}

size_t NavCrowd::agentCount() const {
    return static_cast<size_t>(std::count_if(impl_->agents.begin(), impl_->agents.end(), [](const Agent &a) { return a.alive; }));
}

NavCrowdStats NavCrowd::stats() const {
    NavCrowdStats s = impl_->stats;
    s.agents = static_cast<int64_t>(agentCount());
    return s;
}

void NavCrowd::reportStats(FrameStats &frameStats) const {
    const NavCrowdStats s = stats();
    frameStats.setCounter("navcrowd.agents", s.agents);
    frameStats.setCounter("navcrowd.updates", s.updates);
    frameStats.setCounter("navcrowd.agentSteps", s.agentSteps);
    frameStats.setCounter("navcrowd.repaths", s.repaths);
    frameStats.setCounter("navcrowd.arrivals", s.arrivals);
    frameStats.setCounter("navcrowd.unreachable", s.unreachable);
    frameStats.setCounter("navcrowd.stuck", s.stuck);
}

} // namespace stok
