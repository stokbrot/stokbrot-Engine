#pragma once

#include "stok/core/event_bus.hpp"
#include "stok/core/export.hpp"

#include <entt/entity/registry.hpp>

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

// The world (Task 4.1, decision 026): the entity registry plus an explicit, ordered schedule of systems. Entities are IDs,
// components are plain data in the EnTT registry, systems are functions run in a fixed order of stages:
//
//   stage            runs                  examples
//   PreSimulation    every fixed tick      apply input actions, scripts react to events
//   Physics          every fixed tick      step physics, write results back to transforms
//   PostSimulation   every fixed tick      gameplay reacting to collisions, triggers, damage
//   Presentation     every rendered frame  camera rig, animation, audio listener, particles
//   Extraction       every rendered frame  build the render list with interpolated transforms
//
//   stok::World world;
//   world.addSystem(stok::Stage::PostSimulation, "spin", [](stok::World &w, const stok::StageContext &ctx) {
//       for (auto [entity, spin] : w.registry().view<Spin>().each()) { ... ctx.dt ... }
//   });
//   for (int i = 0; i < step.ticks; ++i) world.runFixedTick(tickSeconds);
//   world.runFrame(frameSeconds, step.alpha);
//
// Systems of a stage run in the order they were added, one after another on the calling thread (a system may use the job
// system inside). The world is not thread-safe: use it on the main thread. Logic lives in systems; a game component may carry hook member functions (decision 117), the systems that call them are generated.
// The scene module depends on core only: components hold asset GUIDs, `runtime` turns them into GPU resources.

namespace stok {

class FrameStats;

using Entity = entt::entity;
inline constexpr entt::null_t NULL_ENTITY{};

enum class Stage : uint8_t { PreSimulation, Physics, PostSimulation, Presentation, Extraction, Count_ };
inline constexpr int STAGE_COUNT = static_cast<int>(Stage::Count_);
STOK_API const char *stageName(Stage stage); // "pre_simulation", ... (stats and Tracy)
STOK_API bool isFixedStage(Stage stage);     // PreSimulation, Physics, PostSimulation

struct StageContext {
    Stage stage = Stage::PreSimulation;
    double dt = 0.0;    // fixed stages: the tick length; frame stages: the frame's delta
    double alpha = 0.0; // frame stages: how far between the last two ticks, [0, 1) (FrameStep::alpha); 0 in fixed stages
    int64_t tick = 0;   // fixed ticks run so far (the current one included in fixed stages)
    int64_t frame = 0;  // frames run so far (the current one included in frame stages)
};

class World;
using SystemFunction = std::function<void(World &, const StageContext &)>;

// Published on the world's event bus (Task 4.6) by World::destroy, immediately, while the entity is still alive with all its components;
// a parent's event comes before its children's.
struct EntityDestroyed {
    Entity entity = entt::null;
};

struct WorldStats {
    int64_t entities = 0;         // alive now
    int64_t entitiesCreated = 0;  // since the world was made
    int64_t entitiesDestroyed = 0;
    int64_t ticks = 0;
    int64_t frames = 0;
    int64_t transformsUpdated = 0; // world matrices recomputed by updateTransforms (transform.hpp), total
    std::array<int64_t, STAGE_COUNT> stageMicroseconds{}; // total time spent in each stage
    std::array<int64_t, STAGE_COUNT> stageSystems{};      // systems registered per stage
};

class STOK_API World {
  public:
    World();
    ~World();
    World(const World &) = delete;
    World &operator=(const World &) = delete;

    // The registry holds every component. Create and destroy entities through the world (it counts them and, from Task 4.2 on,
    // keeps the hierarchy consistent); add, get and view components on the registry directly.
    entt::registry &registry() { return registry_; }
    const entt::registry &registry() const { return registry_; }

    Entity create();
    void destroy(Entity entity); // ignores entities that are not alive; destroys the children too and unlinks from the parent
    bool valid(Entity entity) const { return registry_.valid(entity); }

    // Appends a system to a stage. Names are unique within a stage (a duplicate is refused: false, nothing added) and are
    // used for the Tracy zone and in logs.
    bool addSystem(Stage stage, std::string_view name, SystemFunction function);
    std::vector<std::string> systemNames(Stage stage) const;
    // Removes a system by name (module hot reload, Task 8.3). False if there is none. Not while a stage is running.
    bool removeSystem(Stage stage, std::string_view name);

    void runFixedTick(double tickSeconds);            // PreSimulation, Physics, PostSimulation
    void runFrame(double frameSeconds, double alpha); // Presentation, Extraction

    // The world's event bus (Task 4.6). `publish` runs handlers at once; `enqueue`d events are delivered after every stage (and by flush()).
    EventBus &events() { return events_; }

    void countTransformUpdates(int64_t count) { stats_.transformsUpdated += count; }

    WorldStats stats() const;
    void publishStats(FrameStats &out) const; // scene.entities, scene.ticks, scene.stage.<name>.us, ...

  private:
    struct System {
        std::string name;
        SystemFunction function;
    };
    void runStage(Stage stage, const StageContext &context);

    entt::registry registry_;
    EventBus events_;
    std::array<std::vector<System>, STAGE_COUNT> systems_;
    WorldStats stats_;
    bool running_ = false; // inside runFixedTick/runFrame: adding systems then is a programmer error
};

} // namespace stok
