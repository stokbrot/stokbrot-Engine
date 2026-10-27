#include "stok/game.hpp"
#include "stok/core/frame_stats.hpp"
#include "stok/game/game_module.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <string>
#include <vector>

// Decision 117: behaviour components (stok/game.hpp). The components below register through STOK_COMPONENT like a game module's would; every test
// builds a fresh TypeRegistry and world from the collected parts.

namespace {

std::vector<std::string> g_log;

struct TestSpin {
    float degreesPerSecond = 90.0f;
    void update(game::Entity self, float dt) { self.rotateY(degreesPerSecond * dt); }
};
STOK_COMPONENT(TestSpin, degreesPerSecond)

struct TestHooks {
    int id = 0;
    void start(game::Entity) { g_log.push_back("start" + std::to_string(id)); }
    void earlyUpdate(game::Entity, float) { g_log.push_back("early" + std::to_string(id)); }
    void update(game::Entity, float) { g_log.push_back("update" + std::to_string(id)); }
    void frame(game::Entity, float dt) { g_log.push_back("frame" + std::to_string(id) + (dt > 0.0f ? "+" : "-")); }
    void event(game::Entity self, std::string_view name) { g_log.push_back("event" + std::to_string(id) + ":" + std::string(name) + "@" + self.name()); }
};
STOK_COMPONENT(TestHooks, id)

struct TestDescribed {
    float speed = 1.0f;
    bool enabled = true;
    static void describe(game::Describe<TestDescribed> &d) { d.on("speed").tooltip("Meters per second").range(0.0, 10.0); }
};
STOK_COMPONENT(TestDescribed, speed, enabled)

struct TestMarker { // no fields: an empty component still gets its hooks
    void update(game::Entity, float) { g_log.push_back("marker"); }
};
STOK_COMPONENT(TestMarker)

struct TestPlain { // no hooks: plain data, no system
    int value = 3;
};
STOK_COMPONENT(TestPlain, value)

struct Fixture {
    stok::World world;
    stok::game::Gameplay gameplay{world};
    stok::TypeRegistry types;
    stok::SystemRegistrar systems{world, "game"};

    Fixture() {
        REQUIRE(gameplay.registerSystems());
        game::attachGameplay(world, &gameplay);
        stok::ModulePart::registerAllTypes(types);
        stok::ModulePart::registerAllSystems(systems);
        g_log.clear();
    }
    game::Entity spawn(const char *name) { return game::Entity(world, game::spawn(world, name, glm::vec3(0.0f))); }
    void ticks(int count, double dt = 0.1) {
        for (int i = 0; i < count; ++i) {
            world.runFixedTick(dt);
        }
    }
};

} // namespace

TEST_CASE("Behaviour: components are named after the module and their fields by their own names") {
    Fixture f;
    CHECK(f.types.errors().empty());
    const stok::ComponentInfo *spin = f.types.find("game.TestSpin");
    REQUIRE(spin != nullptr);
    REQUIRE(spin->fields.size() == 1);
    CHECK(spin->fields[0].name == "degreesPerSecond");
    CHECK(f.types.find("game.TestPlain") != nullptr);
    const stok::ComponentInfo *marker = f.types.find("game.TestMarker");
    REQUIRE(marker != nullptr);
    CHECK(marker->isTag);
}

TEST_CASE("Behaviour: describe adds tooltips and ranges to registered fields") {
    Fixture f;
    const stok::ComponentInfo *info = f.types.find("game.TestDescribed");
    REQUIRE(info != nullptr);
    const stok::FieldInfo *speed = info->findField("speed");
    REQUIRE(speed != nullptr);
    CHECK(speed->tooltip == "Meters per second");
    CHECK(speed->max == doctest::Approx(10.0));
    CHECK(info->findField("enabled")->tooltip.empty());
}

TEST_CASE("Behaviour: update runs once per tick through the entity handle") {
    Fixture f;
    game::Entity e = f.spawn("cube");
    e.add<TestSpin>();
    f.ticks(10); // 1 s at 90 deg/s
    const float yaw = glm::degrees(glm::eulerAngles(e.rotation()).y);
    CHECK(yaw == doctest::Approx(90.0f).epsilon(0.01));
}

TEST_CASE("Behaviour: hooks run in their stages, start once per instance") {
    Fixture f;
    game::Entity a = f.spawn("a");
    a.add<TestHooks>(TestHooks{1});
    f.ticks(2);
    CHECK(g_log == std::vector<std::string>{"start1", "early1", "update1", "early1", "update1"});
    g_log.clear();
    game::Entity b = f.spawn("b");
    b.add<TestHooks>(TestHooks{2});
    f.ticks(1);
    std::sort(g_log.begin(), g_log.end()); // entities run newest first; the order between entities is not promised
    CHECK(g_log == std::vector<std::string>{"early1", "early2", "start2", "update1", "update2"}); // only the new one starts
    g_log.clear();
    f.world.runFrame(0.016, 0.0);
    std::sort(g_log.begin(), g_log.end());
    CHECK(g_log == std::vector<std::string>{"frame1+", "frame2+"});
}

TEST_CASE("Behaviour: start runs again after a code reload") {
    Fixture f;
    f.spawn("a").add<TestHooks>(TestHooks{1});
    f.ticks(1);
    f.gameplay.clearCallbacks(); // what the module host does before a reload
    g_log.clear();
    f.ticks(1);
    CHECK(g_log == std::vector<std::string>{"start1", "early1", "update1"});
}

TEST_CASE("Behaviour: an event reaches only the behaviours of its subject") {
    Fixture f;
    game::Entity a = f.spawn("a");
    game::Entity b = f.spawn("b");
    a.add<TestHooks>(TestHooks{1});
    b.add<TestHooks>(TestHooks{2});
    f.ticks(1); // registers the handler
    g_log.clear();
    b.emit("door.open");
    a.send("hit", b);
    game::emit(f.world, "global", game::NO_ENTITY);
    CHECK(g_log == std::vector<std::string>{"event2:door.open@b", "event2:hit@b"});
}

TEST_CASE("Behaviour: an empty component gets its hook too, a plain one no system") {
    Fixture f;
    f.spawn("m").add<TestMarker>();
    f.ticks(2);
    CHECK(g_log == std::vector<std::string>{"marker", "marker"});
    const std::vector<std::string> names = f.world.systemNames(stok::Stage::PostSimulation);
    CHECK(std::count(names.begin(), names.end(), "game.TestPlain.update") == 0);
    CHECK(std::count(names.begin(), names.end(), "game.TestSpin.update") == 1);
}

TEST_CASE("Behaviour: hooks are counted in the stats") {
    Fixture f;
    stok::FrameStats stats;
    f.gameplay.publishStats(stats);
    // TestHooks 5 (start, earlyUpdate, update, frame, event) + TestSpin 1 + TestMarker 1 + PerfBehaviour 1
    CHECK(stats.counters().at("game.behaviour_hooks") == 8);
}

TEST_CASE("Entity: transform helpers agree with the facade") {
    Fixture f;
    game::Entity e = f.spawn("e");
    e.setPosition({1, 2, 3});
    CHECK(game::position(f.world, e.id()) == glm::vec3(1, 2, 3));
    e.move({1, 0, 0});
    CHECK(e.position().x == doctest::Approx(2.0f));
    e.lookAt({2, 2, -7}); // straight toward -Z
    CHECK(e.forward().z == doctest::Approx(-1.0f).epsilon(0.001));
    CHECK(e.up().y == doctest::Approx(1.0f).epsilon(0.001));
    game::Entity other = f.spawn("other");
    other.setPosition({2, 2, 3});
    CHECK(e.distanceTo(other) == doctest::Approx(0.0f));
    CHECK(e.find("other") == other);
    CHECK_FALSE(e.find("nobody").valid());
    e.destroy();
    CHECK_FALSE(e.valid());
    CHECK(e.position() == glm::vec3(0.0f)); // a dead handle is accepted
}

namespace {

struct PerfBehaviour {
    float degreesPerSecond = 90.0f;
    void update(game::Entity self, float dt) { self.rotateY(degreesPerSecond * dt); }
};
STOK_COMPONENT(PerfBehaviour, degreesPerSecond)

struct PerfManual {
    float degreesPerSecond = 90.0f;
};

double seconds(std::chrono::steady_clock::time_point from) {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count();
}

} // namespace

TEST_CASE("Behaviour: update hook costs what a hand-written system costs (slow)" * doctest::test_suite("slow")) {
    // Two identical worlds (same engine systems, same entity count); one runs a hand-written system over PerfManual, the other the generated
    // hook of PerfBehaviour. Both go through runFixedTick, so scheduler and std::function costs are on both sides.
    Fixture hand;
    Fixture hook;
    constexpr int ENTITIES = 100000;
    hand.systems.add(stok::Stage::PostSimulation, "perf.manual", [](stok::World &world, const stok::StageContext &context) {
        const float dt = static_cast<float>(context.dt);
        for (auto [entity, spin] : world.registry().view<PerfManual>().each()) {
            stok::Transform &t = world.registry().get<stok::Transform>(entity);
            t.rotation = glm::normalize(t.rotation * glm::angleAxis(glm::radians(spin.degreesPerSecond * dt), glm::vec3(0.0f, 1.0f, 0.0f)));
        }
    });
    for (int i = 0; i < ENTITIES; ++i) {
        game::Entity a(hand.world, hand.world.create());
        a.add<stok::Transform>();
        a.add<PerfManual>();
        game::Entity b(hook.world, hook.world.create());
        b.add<stok::Transform>();
        b.add<PerfBehaviour>();
    }
    double bestHand = 1e9;
    double bestHook = 1e9;
    for (int repeat = 0; repeat < 7; ++repeat) {
        auto start = std::chrono::steady_clock::now();
        for (int i = 0; i < 5; ++i) {
            hand.world.runFixedTick(0.02);
        }
        bestHand = std::min(bestHand, seconds(start));
        start = std::chrono::steady_clock::now();
        for (int i = 0; i < 5; ++i) {
            hook.world.runFixedTick(0.02);
        }
        bestHook = std::min(bestHook, seconds(start));
    }
#ifdef NDEBUG
    MESSAGE("hand-written ", bestHand * 1000.0, " ms, behaviour hook ", bestHook * 1000.0, " ms (5 ticks, ", ENTITIES, " entities)");
    CHECK(bestHook <= bestHand * 1.05);
#else
    MESSAGE("not optimised: hand-written ", bestHand * 1000.0, " ms, behaviour hook ", bestHook * 1000.0, " ms (not compared)");
#endif
}
