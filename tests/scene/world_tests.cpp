// Task 4.1: the world, its registry and the stage schedule.
#include "stok/core/frame_clock.hpp"
#include "stok/core/frame_stats.hpp"
#include "stok/scene/components.hpp"
#include "stok/scene/world.hpp"

#include <doctest/doctest.h>

#include <string>
#include <vector>

using stok::Stage;
using stok::StageContext;
using stok::World;

namespace {

// a system that only records that it ran
stok::SystemFunction recorder(std::vector<std::string> &log, std::string name) {
    return [&log, name](World &, const StageContext &) { log.push_back(name); };
}

struct Counter {
    int value = 0;
};

} // namespace

TEST_CASE("World: stages run in the fixed order and systems in the order they were added") {
    World world;
    std::vector<std::string> log;
    // added deliberately out of stage order: the stage decides when a system runs, not the call order
    REQUIRE(world.addSystem(Stage::Extraction, "extract", recorder(log, "extract")));
    REQUIRE(world.addSystem(Stage::PostSimulation, "post", recorder(log, "post")));
    REQUIRE(world.addSystem(Stage::PreSimulation, "pre_a", recorder(log, "pre_a")));
    REQUIRE(world.addSystem(Stage::Physics, "physics", recorder(log, "physics")));
    REQUIRE(world.addSystem(Stage::PreSimulation, "pre_b", recorder(log, "pre_b")));
    REQUIRE(world.addSystem(Stage::Presentation, "present", recorder(log, "present")));

    world.runFixedTick(1.0 / 60.0);
    CHECK(log == std::vector<std::string>{"pre_a", "pre_b", "physics", "post"});
    log.clear();
    world.runFrame(1.0 / 60.0, 0.25);
    CHECK(log == std::vector<std::string>{"present", "extract"});
    CHECK(world.systemNames(Stage::PreSimulation) == std::vector<std::string>{"pre_a", "pre_b"});
}

TEST_CASE("World: a duplicate system name in a stage is refused, the same name in another stage is fine") {
    World world;
    std::vector<std::string> log;
    CHECK(world.addSystem(Stage::Physics, "step", recorder(log, "first")));
    CHECK_FALSE(world.addSystem(Stage::Physics, "step", recorder(log, "second")));
    CHECK(world.addSystem(Stage::Presentation, "step", recorder(log, "other stage")));
    world.runFixedTick(0.01);
    CHECK(log == std::vector<std::string>{"first"});
    CHECK(world.stats().stageSystems[static_cast<size_t>(Stage::Physics)] == 1);
}

TEST_CASE("World: driven by the FrameClock, fixed stages run exactly once per tick and frame stages once per frame") {
    World world;
    int fixedRuns = 0, frameRuns = 0;
    world.addSystem(Stage::Physics, "count ticks", [&](World &, const StageContext &) { ++fixedRuns; });
    world.addSystem(Stage::Extraction, "count frames", [&](World &, const StageContext &) { ++frameRuns; });

    // 600 frames of 7 ms at 60 Hz: 4.2 s simulated, so exactly floor(4.2 x 60) = 252 ticks
    stok::FrameClock clock({.tickRate = 60});
    int64_t ticks = 0;
    for (int frame = 0; frame < 600; ++frame) {
        const stok::FrameStep step = clock.advance(7'000'000);
        for (int t = 0; t < step.ticks; ++t) {
            world.runFixedTick(clock.tickSeconds());
        }
        ticks += step.ticks;
        world.runFrame(7e-3, step.alpha);
    }
    CHECK(ticks == 252);
    CHECK(fixedRuns == 252);
    CHECK(frameRuns == 600);
    CHECK(world.stats().ticks == 252);
    CHECK(world.stats().frames == 600);
}

TEST_CASE("World: the stage context carries dt, alpha and the tick and frame numbers") {
    World world;
    StageContext seenFixed, seenFrame;
    world.addSystem(Stage::PostSimulation, "fixed", [&](World &, const StageContext &c) { seenFixed = c; });
    world.addSystem(Stage::Presentation, "frame", [&](World &, const StageContext &c) { seenFrame = c; });
    world.runFixedTick(0.02);
    world.runFixedTick(0.02);
    world.runFrame(0.05, 0.5);
    CHECK(seenFixed.stage == Stage::PostSimulation);
    CHECK(seenFixed.dt == 0.02);
    CHECK(seenFixed.alpha == 0.0);
    CHECK(seenFixed.tick == 2);
    CHECK(seenFixed.frame == 0);
    CHECK(seenFrame.stage == Stage::Presentation);
    CHECK(seenFrame.dt == 0.05);
    CHECK(seenFrame.alpha == 0.5);
    CHECK(seenFrame.tick == 2);
    CHECK(seenFrame.frame == 1);
}

TEST_CASE("World: systems work on components through registry views") {
    World world;
    const stok::Entity a = world.create(), b = world.create(), plain = world.create();
    world.registry().emplace<Counter>(a);
    world.registry().emplace<Counter>(b, 10);
    world.addSystem(Stage::PostSimulation, "increment", [](World &w, const StageContext &) {
        for (auto [entity, counter] : w.registry().view<Counter>().each()) {
            ++counter.value;
        }
    });
    for (int i = 0; i < 3; ++i) {
        world.runFixedTick(0.01);
    }
    CHECK(world.registry().get<Counter>(a).value == 3);
    CHECK(world.registry().get<Counter>(b).value == 13);
    CHECK_FALSE(world.registry().all_of<Counter>(plain));
}

TEST_CASE("World: entity counts follow create and destroy, destroying twice or a dead entity is harmless") {
    World world;
    std::vector<stok::Entity> entities;
    for (int i = 0; i < 100; ++i) {
        entities.push_back(world.create());
    }
    for (int i = 0; i < 100; i += 2) {
        world.destroy(entities[static_cast<size_t>(i)]);
    }
    world.destroy(entities[0]); // already gone
    world.destroy(stok::NULL_ENTITY);
    CHECK_FALSE(world.valid(entities[0]));
    CHECK(world.valid(entities[1]));
    const stok::WorldStats s = world.stats();
    CHECK(s.entities == 50);
    CHECK(s.entitiesCreated == 100);
    CHECK(s.entitiesDestroyed == 50);

    stok::FrameStats stats;
    world.runFrame(0.016, 0.0);
    world.publishStats(stats);
    CHECK(stats.frameCount() == 0); // publishing adds counters, not frames
}

TEST_CASE("World: stage names for stats and Tracy") {
    CHECK(std::string(stok::stageName(Stage::PreSimulation)) == "pre_simulation");
    CHECK(std::string(stok::stageName(Stage::Extraction)) == "extraction");
    CHECK(stok::isFixedStage(Stage::Physics));
    CHECK_FALSE(stok::isFixedStage(Stage::Presentation));
}

TEST_CASE("World: destroying an entity publishes EntityDestroyed while it is alive, parent before children, and queued events wait for the stage end") {
    World world;
    std::vector<std::string> log;
    const stok::Entity parent = world.create();
    const stok::Entity child = world.create();
    world.registry().emplace<Counter>(parent, Counter{1});
    world.registry().emplace<Counter>(child, Counter{2});
    world.registry().emplace<stok::Hierarchy>(child).parent = parent;
    world.registry().emplace<stok::Hierarchy>(parent).firstChild = child;
    auto sub = world.events().subscribe<stok::EntityDestroyed>([&](const stok::EntityDestroyed &e) {
        log.push_back("destroyed " + std::to_string(world.valid(e.entity) ? world.registry().get<Counter>(e.entity).value : -1));
    });
    world.destroy(parent);
    CHECK(log == std::vector<std::string>{"destroyed 1", "destroyed 2"});
    CHECK(world.stats().entities == 0);
    world.destroy(parent); // already gone: no second event
    CHECK(log.size() == 2);

    // an event queued by a system is delivered after its stage, before the next stage starts
    struct Tick {
        int stage = 0;
    };
    auto tickSub = world.events().subscribe<Tick>([&](const Tick &t) { log.push_back("tick event from stage " + std::to_string(t.stage)); });
    log.clear();
    world.addSystem(Stage::PreSimulation, "queue", [&](World &w, const StageContext &) {
        w.events().enqueue(Tick{0});
        log.push_back("queued");
    });
    world.addSystem(Stage::PreSimulation, "after", [&](World &, const StageContext &) { log.push_back("same stage, later system"); });
    world.addSystem(Stage::Physics, "next", [&](World &, const StageContext &) { log.push_back("next stage"); });
    world.runFixedTick(1.0 / 60.0);
    CHECK(log == std::vector<std::string>{"queued", "same stage, later system", "tick event from stage 0", "next stage"});
}
