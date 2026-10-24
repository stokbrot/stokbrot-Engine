#include "stok/runtime/nav_runtime.hpp"

#include "stok/core/frame_stats.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"
#include "stok/scene/transform.hpp"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <vector>

STOK_DEFINE_LOG_CATEGORY(NavGlue, "nav.runtime")

namespace stok {

namespace {

uint32_t idOf(Entity entity) {
    return static_cast<uint32_t>(entt::to_integral(entity));
}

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

struct Box {
    glm::vec3 min;
    glm::vec3 max;
};

// The static, solid box colliders of the world as axis-aligned boxes (a rotated one as its bounding box)
std::vector<Box> staticBoxes(const entt::registry &registry) {
    std::vector<Box> boxes;
    for (auto [entity, collider] : registry.view<const Collider>().each()) {
        if (collider.trigger || collider.shape != ColliderShape::Box) {
            continue;
        }
        const RigidBody *body = registry.try_get<RigidBody>(entity);
        if (body && body->kind != BodyKind::Static) {
            continue;
        }
        const Transform pose = worldPose(registry, entity);
        const glm::vec3 half = collider.halfExtents * glm::abs(pose.scale);
        glm::vec3 lo(1e30f), hi(-1e30f);
        for (int corner = 0; corner < 8; ++corner) {
            const glm::vec3 local((corner & 1) ? half.x : -half.x, (corner & 2) ? half.y : -half.y, (corner & 4) ? half.z : -half.z);
            const glm::vec3 world = pose.position + pose.rotation * local;
            lo = glm::min(lo, world);
            hi = glm::max(hi, world);
        }
        boxes.push_back({lo, hi});
    }
    return boxes;
}

uint64_t signatureOf(const std::vector<Box> &boxes) {
    uint64_t hash = 1469598103934665603ull;
    const auto mix = [&hash](float value) {
        hash = (hash ^ std::bit_cast<uint32_t>(value)) * 1099511628211ull;
    };
    for (const Box &box : boxes) {
        for (int i = 0; i < 3; ++i) {
            mix(box.min[i]);
            mix(box.max[i]);
        }
    }
    return hash ^ boxes.size();
}

} // namespace

NavRuntime::NavRuntime(World &world) : world_(world) {}

NavRuntime::~NavRuntime() = default;

void NavRuntime::install() {
    if (installed_) {
        return;
    }
    installed_ = true;
    world_.addSystem(Stage::Physics, "nav_agents", [this](World &, const StageContext &context) { update(context.dt); });
}

void NavRuntime::ensureMesh() {
    const std::vector<Box> boxes = staticBoxes(world_.registry());
    const uint64_t signature = signatureOf(boxes);
    if (built_ && signature == signature_) {
        return;
    }
    STOK_PROFILE_ZONE("NavRuntime::buildMesh");
    built_ = true;
    signature_ = signature;
    // agents belong to the old crowd: they are added to the new one on this tick
    agents_.clear();
    crowd_.reset();
    mesh_.reset();
    stats_.boxes = static_cast<int64_t>(boxes.size());
    if (boxes.empty()) {
        return;
    }
    NavGeometry geometry;
    for (const Box &box : boxes) {
        geometry.addBox(box.min, box.max);
    }
    std::string error;
    const auto start = std::chrono::steady_clock::now();
    mesh_ = NavMesh::build(geometry, NavMeshConfig{}, &error);
    stats_.buildMicros = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count();
    ++stats_.meshBuilds;
    if (!mesh_) {
        STOK_LOG_ERROR(NavGlue, "no navmesh: {}", error);
        return;
    }
    crowd_ = NavCrowd::create(*mesh_, NavCrowdConfig{}, &error);
    if (!crowd_) {
        STOK_LOG_ERROR(NavGlue, "no crowd: {}", error);
    }
    STOK_LOG_INFO(NavGlue, "navmesh built from {} box(es) in {} us", boxes.size(), stats_.buildMicros);
}

NavPath NavRuntime::findPath(const glm::vec3 &from, const glm::vec3 &to) {
    ensureMesh();
    return mesh_ ? mesh_->findPath(from, to) : NavPath{};
}

void NavRuntime::update(double dt) {
    entt::registry &registry = world_.registry();
    auto view = registry.view<NavAgent, CharacterController, Transform>();
    if (view.begin() == view.end() && agents_.empty()) {
        return;
    }
    STOK_PROFILE_ZONE("NavRuntime::update");
    ensureMesh();
    if (!crowd_) {
        return;
    }
    std::vector<uint32_t> orphans;
    for (const auto &[id, agent] : agents_) {
        const Entity entity = static_cast<Entity>(id);
        if (!registry.valid(entity) || !registry.all_of<NavAgent, CharacterController, Transform>(entity)) {
            orphans.push_back(id);
        }
    }
    for (const uint32_t id : orphans) {
        crowd_->removeAgent(agents_[id].id);
        agents_.erase(id);
        ++stats_.agentsRemoved;
    }
    for (auto [entity, nav, controller, transform] : view.each()) {
        auto it = agents_.find(idOf(entity));
        if (it == agents_.end()) {
            NavAgentDesc desc;
            desc.position = transform.position;
            desc.radius = controller.radius;
            desc.height = controller.height;
            desc.maxSpeed = std::max(nav.speed, 0.1f);
            std::string error;
            const NavAgentId id = crowd_->addAgent(desc, &error);
            if (!id.valid()) {
                STOK_LOG_ERROR(NavGlue, "entity {}: no agent: {}", idOf(entity), error);
                continue;
            }
            it = agents_.emplace(idOf(entity), Agent{id, desc.maxSpeed}).first;
            ++stats_.agentsAdded;
        }
        const NavAgentId id = it->second.id;
        crowd_->setPosition(id, transform.position);
        if (nav.stopRequested) {
            crowd_->stop(id);
            nav.stopRequested = false;
            nav.moveRequested = false;
        }
        if (nav.moveRequested) {
            nav.pathStatus = static_cast<int32_t>(crowd_->setTarget(id, nav.target));
            nav.moveRequested = false;
            ++stats_.requests;
        }
    }
    crowd_->update(static_cast<float>(dt));
    for (auto [entity, nav, controller, transform] : view.each()) {
        const auto it = agents_.find(idOf(entity));
        if (it == agents_.end()) {
            continue;
        }
        nav.velocity = crowd_->desiredVelocity(it->second.id) * (nav.speed / it->second.createdSpeed);
        nav.state = static_cast<int32_t>(crowd_->state(it->second.id));
    }
}

void NavRuntime::publishStats(FrameStats &out) const {
    out.setCounter("nav.meshBuilds", stats_.meshBuilds);
    out.setCounter("nav.agents", static_cast<int64_t>(agents_.size()));
    out.setCounter("nav.agentsAdded", stats_.agentsAdded);
    out.setCounter("nav.requests", stats_.requests);
    out.setCounter("nav.boxes", stats_.boxes);
    out.setCounter("nav.buildMicros", stats_.buildMicros);
    if (crowd_) {
        crowd_->reportStats(out);
    }
}

} // namespace stok
