#include "stok/scene/world.hpp"

#include "scene/scene_log.hpp"
#include "stok/core/assert.hpp"
#include "stok/core/frame_stats.hpp"
#include "stok/core/profile.hpp"
#include "stok/scene/components.hpp"

#include <chrono>
#include <string>

STOK_DEFINE_LOG_CATEGORY(Scene, "scene")

namespace stok {

namespace {

constexpr const char *STAGE_NAMES[STAGE_COUNT] = {"pre_simulation", "physics", "post_simulation", "presentation", "extraction"};

} // namespace

const char *stageName(Stage stage) {
    const int index = static_cast<int>(stage);
    return index >= 0 && index < STAGE_COUNT ? STAGE_NAMES[index] : "invalid";
}

bool isFixedStage(Stage stage) {
    return stage == Stage::PreSimulation || stage == Stage::Physics || stage == Stage::PostSimulation;
}

World::World() = default;

World::~World() {
    STOK_LOG_DEBUG(Scene, "world destroyed with {} entities", stats_.entities);
}

Entity World::create() {
    ++stats_.entities;
    ++stats_.entitiesCreated;
    return registry_.create();
}

void World::destroy(Entity entity) {
    if (!registry_.valid(entity)) {
        return;
    }
    events_.publish(EntityDestroyed{entity});
    if (const Hierarchy *h = registry_.try_get<Hierarchy>(entity)) {
        const Hierarchy links = *h;
        // unlink from the parent, then destroy the whole subtree below
        if (links.parent != entt::null) {
            if (links.prevSibling != entt::null) {
                registry_.get<Hierarchy>(links.prevSibling).nextSibling = links.nextSibling;
            } else {
                registry_.get<Hierarchy>(links.parent).firstChild = links.nextSibling;
            }
            if (links.nextSibling != entt::null) {
                registry_.get<Hierarchy>(links.nextSibling).prevSibling = links.prevSibling;
            }
        }
        Entity child = links.firstChild;
        while (child != entt::null) {
            const Entity next = registry_.get<Hierarchy>(child).nextSibling;
            registry_.get<Hierarchy>(child).parent = entt::null; // already unlinking the whole subtree
            destroy(child);
            child = next;
        }
    }
    registry_.destroy(entity);
    --stats_.entities;
    ++stats_.entitiesDestroyed;
}

bool World::addSystem(Stage stage, std::string_view name, SystemFunction function) {
    STOK_VERIFY(static_cast<int>(stage) >= 0 && static_cast<int>(stage) < STAGE_COUNT, "addSystem: invalid stage {}", static_cast<int>(stage));
    STOK_VERIFY(!running_, "addSystem('{}') while the world is running a stage", name);
    STOK_VERIFY(static_cast<bool>(function), "addSystem('{}') without a function", name);
    std::vector<System> &list = systems_[static_cast<size_t>(stage)];
    for (const System &system : list) {
        if (system.name == name) {
            STOK_LOG_ERROR(Scene, "system '{}' is already in stage {}; not added again", name, stageName(stage));
            return false;
        }
    }
    list.push_back({std::string(name), std::move(function)});
    ++stats_.stageSystems[static_cast<size_t>(stage)];
    return true;
}

bool World::removeSystem(Stage stage, std::string_view name) {
    STOK_VERIFY(!running_, "removeSystem('{}') while the world is running a stage", name);
    std::vector<System> &list = systems_[static_cast<size_t>(stage)];
    for (auto it = list.begin(); it != list.end(); ++it) {
        if (it->name == name) {
            list.erase(it);
            --stats_.stageSystems[static_cast<size_t>(stage)];
            return true;
        }
    }
    return false;
}

std::vector<std::string> World::systemNames(Stage stage) const {
    std::vector<std::string> names;
    for (const System &system : systems_[static_cast<size_t>(stage)]) {
        names.push_back(system.name);
    }
    return names;
}

void World::runStage(Stage stage, const StageContext &context) {
    STOK_PROFILE_ZONE_DYNAMIC(stageName(stage));
    const auto started = std::chrono::steady_clock::now();
    for (System &system : systems_[static_cast<size_t>(stage)]) {
        STOK_PROFILE_ZONE_DYNAMIC(system.name.c_str());
        system.function(*this, context);
    }
    events_.flush(); // queued events arrive at the stage boundary, never in the middle of a stage
    stats_.stageMicroseconds[static_cast<size_t>(stage)] +=
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started).count();
}

void World::runFixedTick(double tickSeconds) {
    STOK_PROFILE_ZONE("world tick");
    running_ = true;
    ++stats_.ticks;
    StageContext context;
    context.dt = tickSeconds;
    context.tick = stats_.ticks;
    context.frame = stats_.frames;
    for (const Stage stage : {Stage::PreSimulation, Stage::Physics, Stage::PostSimulation}) {
        context.stage = stage;
        runStage(stage, context);
    }
    running_ = false;
}

void World::runFrame(double frameSeconds, double alpha) {
    STOK_PROFILE_ZONE("world frame");
    running_ = true;
    ++stats_.frames;
    StageContext context;
    context.dt = frameSeconds;
    context.alpha = alpha;
    context.tick = stats_.ticks;
    context.frame = stats_.frames;
    for (const Stage stage : {Stage::Presentation, Stage::Extraction}) {
        context.stage = stage;
        runStage(stage, context);
    }
    running_ = false;
}

WorldStats World::stats() const {
    return stats_;
}

void World::publishStats(FrameStats &out) const {
    out.setCounter("scene.entities", stats_.entities);
    out.setCounter("scene.entities_created", stats_.entitiesCreated);
    out.setCounter("scene.entities_destroyed", stats_.entitiesDestroyed);
    out.setCounter("scene.ticks", stats_.ticks);
    out.setCounter("scene.frames", stats_.frames);
    out.setCounter("scene.transforms.updated", stats_.transformsUpdated);
    events_.publishStats(out);
    for (int s = 0; s < STAGE_COUNT; ++s) {
        const std::string prefix = std::string("scene.stage.") + STAGE_NAMES[s];
        out.setCounter(prefix + ".us", stats_.stageMicroseconds[static_cast<size_t>(s)]);
        out.setCounter(prefix + ".systems", stats_.stageSystems[static_cast<size_t>(s)]);
    }
}

} // namespace stok
