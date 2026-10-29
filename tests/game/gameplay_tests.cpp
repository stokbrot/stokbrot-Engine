#include "stok/core/frame_stats.hpp"
#include "stok/game/gameplay.hpp"
#include "stok/physics/physics_world.hpp"
#include "stok/platform/input.hpp"
#include "stok/platform/input_actions.hpp"
#include "stok/scene/components.hpp"

#include <doctest/doctest.h>

#include <string>
#include <vector>

// Task 8.6 (decision 065): the gameplay façade over a world, with the physics backend connected for the raycast case.

namespace {

namespace game = stok::game;

struct GameFixture {
    stok::World world;
    stok::game::Gameplay gameplay{world};

    GameFixture() {
        REQUIRE(gameplay.registerSystems());
        game::attachGameplay(world, &gameplay);
    }
    void ticks(int count, double dt = 0.1) {
        for (int i = 0; i < count; ++i) {
            world.runFixedTick(dt);
        }
    }
};

} // namespace

TEST_CASE("Gameplay: entities spawn, are found by name, move and are destroyed") {
    GameFixture f;
    const game::EntityId door = game::spawn(f.world, "door", {1, 2, 3});
    CHECK(game::alive(f.world, door));
    CHECK(game::find(f.world, "door") == door);
    CHECK(game::find(f.world, "nothing") == game::NO_ENTITY);
    CHECK(game::name(f.world, door) == "door");
    CHECK(game::position(f.world, door).y == doctest::Approx(2.0f));
    game::setPosition(f.world, door, {5, 0, 0});
    CHECK(game::position(f.world, door).x == doctest::Approx(5.0f));
    game::setRotation(f.world, door, glm::quat(glm::vec3(0.0f, 1.0f, 0.0f)));
    CHECK(game::rotation(f.world, door).y != doctest::Approx(0.0f));
    game::destroy(f.world, door);
    CHECK_FALSE(game::alive(f.world, door));
    // a dead handle is accepted everywhere
    game::destroy(f.world, door);
    game::setPosition(f.world, door, {1, 1, 1});
    CHECK(game::position(f.world, door) == glm::vec3(0.0f));
    CHECK(game::name(f.world, door).empty());
    CHECK_FALSE(game::alive(f.world, game::NO_ENTITY));
}

TEST_CASE("Gameplay: timers fire in simulation time, in order, and can be cancelled") {
    GameFixture f;
    std::vector<std::string> log;
    game::after(f.world, 0.35, [&] { log.push_back("b"); });
    game::after(f.world, 0.15, [&] { log.push_back("a"); });
    const game::TimerId cancelled = game::after(f.world, 0.25, [&] { log.push_back("x"); });
    int ticksSeen = 0;
    game::every(f.world, 0.2, [&] { ++ticksSeen; });
    game::cancel(f.world, cancelled);
    f.ticks(5); // 0.5 s
    CHECK(log == std::vector<std::string>{"a", "b"});
    CHECK(ticksSeen == 2); // at 0.2 and 0.4
    CHECK(game::time(f.world) == doctest::Approx(0.5));
}

TEST_CASE("Gameplay: a timer may make new timers and a repeating one cancels itself") {
    GameFixture f;
    int count = 0;
    game::TimerId repeating = 0;
    game::after(f.world, 0.1, [&] { game::after(f.world, 0.1, [&] { count += 100; }); });
    repeating = game::every(f.world, 0.1, [&] {
        if (++count >= 3) {
            game::cancel(f.world, repeating);
        }
    });
    f.ticks(10);
    CHECK(count == 103);
}

TEST_CASE("Gameplay: events reach handlers by name with their subject and handlers can be removed") {
    GameFixture f;
    const game::EntityId subject = game::spawn(f.world, "s", {0, 0, 0});
    int a = 0, b = 0;
    game::EntityId seen = game::NO_ENTITY;
    const game::HandlerId first = game::onEvent(f.world, "ping", [&](game::EntityId who) { ++a; seen = who; });
    game::onEvent(f.world, "ping", [&](game::EntityId) { ++b; });
    game::onEvent(f.world, "other", [&](game::EntityId) { b += 100; });
    game::emit(f.world, "ping", subject);
    CHECK(a == 1);
    CHECK(b == 1);
    CHECK(seen == subject);
    game::offEvent(f.world, first);
    game::emit(f.world, "ping");
    CHECK(a == 1);
    CHECK(b == 2);
}

TEST_CASE("Gameplay: a handler may emit and remove handlers while it runs") {
    GameFixture f;
    int inner = 0;
    game::HandlerId self = 0;
    self = game::onEvent(f.world, "outer", [&](game::EntityId) {
        game::offEvent(f.world, self);
        game::emit(f.world, "inner");
    });
    game::onEvent(f.world, "inner", [&](game::EntityId) { ++inner; });
    game::emit(f.world, "outer");
    game::emit(f.world, "outer");
    CHECK(inner == 1);
}

TEST_CASE("Gameplay: spawnPrefab goes to the prefab backend and is counted") {
    GameFixture f;
    CHECK(game::spawnPrefab(f.world, "project://assets/crate.prefab", {1, 0, 0}) == game::NO_ENTITY); // no backend
    std::string asked;
    f.gameplay.setPrefabBackend([&](std::string_view source, const glm::vec3 &position) {
        asked = std::string(source) + "@" + std::to_string(int(position.x));
        return game::spawn(f.world, "crate", position);
    });
    const game::EntityId id = game::spawnPrefab(f.world, "project://assets/crate.prefab", {4, 0, 0});
    CHECK(id != game::NO_ENTITY);
    CHECK(asked == "project://assets/crate.prefab@4");
    stok::FrameStats stats;
    f.gameplay.publishStats(stats);
    CHECK(stats.counters().at("game.prefabs") == 1);
}

TEST_CASE("Gameplay: sounds are logged with their time and go to the backend") {
    GameFixture f;
    std::vector<std::string> heard;
    f.gameplay.setSoundBackend([&](std::string_view name, const glm::vec3 &position) { heard.push_back(std::string(name) + ":" + std::to_string(int(position.x))); });
    f.ticks(5);
    game::playSound(f.world, "boom", {7, 0, 0});
    CHECK(heard == std::vector<std::string>{"boom:7"});
    REQUIRE(f.gameplay.soundLog().size() == 1);
    CHECK(f.gameplay.soundLog()[0] == "boom@0.50");
    stok::FrameStats stats;
    f.gameplay.publishStats(stats);
    CHECK(stats.counters().at("game.sounds") == 1);
}

TEST_CASE("Gameplay: clearCallbacks drops timers and handlers and callbacksStale says so once") {
    GameFixture f;
    uint32_t seen = UINT32_MAX;
    CHECK(game::callbacksStale(f.world, seen));
    CHECK_FALSE(game::callbacksStale(f.world, seen));
    int fired = 0;
    game::after(f.world, 0.1, [&] { ++fired; });
    game::onEvent(f.world, "e", [&](game::EntityId) { ++fired; });
    f.gameplay.clearCallbacks();
    f.ticks(5);
    game::emit(f.world, "e");
    CHECK(fired == 0);
    CHECK(game::callbacksStale(f.world, seen));
    CHECK_FALSE(game::callbacksStale(f.world, seen));
    CHECK(game::time(f.world) == doctest::Approx(0.5)); // time keeps running
}

TEST_CASE("Gameplay: without a Gameplay attached every function does nothing") {
    stok::World world;
    CHECK(game::onEvent(world, "e", [](game::EntityId) {}) == 0);
    CHECK(game::after(world, 1.0, [] {}) == 0);
    game::emit(world, "e");
    game::playSound(world, "s", {});
    CHECK_FALSE(game::raycast(world, {}, {0, 0, 1}, 1.0f).has_value());
    CHECK(game::time(world) == 0.0);
}

TEST_CASE("Gameplay: raycast goes through the backend and finds the entity of a physics body") {
    GameFixture f;
    std::string error;
    auto physics = stok::PhysicsWorld::create({}, &error);
    REQUIRE_MESSAGE(physics, error);
    const game::EntityId crate = game::spawn(f.world, "crate", {0, 1, 5});
    stok::PhysicsBodyDesc desc;
    desc.type = stok::PhysicsBodyType::Static;
    desc.shape = stok::PhysicsShapeDesc::box({0.5f, 0.5f, 0.5f});
    desc.position = {0, 1, 5};
    desc.userData = crate;
    REQUIRE_MESSAGE(physics->createBody(desc, &error).valid(), error);
    f.gameplay.setRaycastBackend([&](const glm::vec3 &origin, const glm::vec3 &direction, float maxDistance, game::EntityId) -> std::optional<game::RayHit> {
        const auto hit = physics->raycast(origin, direction, maxDistance);
        if (!hit) {
            return std::nullopt;
        }
        return game::RayHit{static_cast<game::EntityId>(hit->userData), hit->position, hit->normal, hit->distance};
    });
    const auto hit = game::raycast(f.world, {0, 1, 0}, {0, 0, 1}, 20.0f);
    REQUIRE(hit.has_value());
    CHECK(hit->entity == crate);
    CHECK(hit->distance == doctest::Approx(4.5f).epsilon(1e-3));
    CHECK_FALSE(game::raycast(f.world, {0, 1, 0}, {0, 0, -1}, 20.0f).has_value());
}

TEST_CASE("Gameplay: actions and look angles come from the program and read as zero without them") {
    GameFixture f;
    CHECK_FALSE(game::actionDown(f.world, "Jump"));
    CHECK(game::actionAxis(f.world, "Zoom") == 0.0f);
    CHECK(game::lookAngles(f.world) == glm::vec2(0.0f));

    std::string error;
    const auto map = stok::ActionMap::parse(R"({"version":1,"contexts":[{"name":"gameplay","actions":[
        {"name":"Jump","type":"button","bindings":[{"key":"Space"}]},
        {"name":"Move","type":"axis2d","bindings":[{"keys":{"up":"W","down":"S","left":"A","right":"D"}}]}]}]})", "test", &error);
    REQUIRE_MESSAGE(map.has_value(), error);
    stok::ActionState actions(*map);
    f.gameplay.setActions(&actions);
    f.gameplay.setLookBackend([] { return glm::vec2(0.5f, -0.25f); });

    stok::InputState input;
    stok::InputEvent space;
    space.type = stok::InputEventType::KeyDown;
    space.key = stok::Key::Space;
    input.apply(space);
    stok::InputEvent w = space;
    w.key = stok::Key::W;
    input.apply(w);
    actions.update(input);
    CHECK(game::actionDown(f.world, "Jump"));
    CHECK(game::actionPressed(f.world, "Jump"));
    CHECK_FALSE(game::actionReleased(f.world, "Jump"));
    CHECK(game::actionAxis2(f.world, "Move") == glm::vec2(0.0f, 1.0f));
    CHECK_FALSE(game::actionDown(f.world, "Unknown"));
    CHECK(game::lookAngles(f.world) == glm::vec2(0.5f, -0.25f));
    f.gameplay.setActions(nullptr);
}

TEST_CASE("Gameplay: an effect is an emitter entity that points where asked and ends after its time") {
    GameFixture f;
    const game::EntityId effect = game::spawnEffect(f.world, "sparks", {1, 2, 3}, {0, 0, 1}, 0.25f);
    REQUIRE(game::alive(f.world, effect));
    const auto &emitter = f.world.registry().get<stok::ParticleEmitter>(static_cast<stok::Entity>(effect));
    CHECK(emitter.effect == "sparks");
    CHECK(emitter.serial == 1);
    CHECK(game::position(f.world, effect).z == doctest::Approx(3.0f));
    const game::EntityId second = game::spawnEffect(f.world, "sparks", {0, 0, 0}, {0, 1, 0}, 1.0f);
    CHECK(f.world.registry().get<stok::ParticleEmitter>(static_cast<stok::Entity>(second)).serial == 2); // a new serial: its burst fires again
    // +Z of the effect follows the direction: straight up turns local Z into world Y
    const glm::vec3 axis = game::rotation(f.world, second) * glm::vec3(0.0f, 0.0f, 1.0f);
    CHECK(axis.y == doctest::Approx(1.0f).epsilon(1e-4));
    f.ticks(2); // 0.2 s: both still there
    CHECK(game::alive(f.world, effect));
    f.ticks(1); // 0.3 s: the short one is gone, the long one stays
    CHECK_FALSE(game::alive(f.world, effect));
    CHECK(game::alive(f.world, second));
    f.ticks(10);
    CHECK_FALSE(game::alive(f.world, second));
    stok::FrameStats stats;
    f.gameplay.publishStats(stats);
    CHECK(stats.counters().at("game.effects") == 2);
    CHECK(stats.counters().at("game.effects.live") == 0);
    // at most 128 live: the oldest goes first
    for (int i = 0; i < 130; ++i) {
        game::spawnEffect(f.world, "x", {0, 0, 0}, {0, 1, 0}, 100.0f);
    }
    stok::FrameStats more;
    f.gameplay.publishStats(more);
    CHECK(more.counters().at("game.effects.live") == 128);
}

TEST_CASE("Gameplay: spawnEffect without services does nothing") {
    stok::World world;
    CHECK(game::spawnEffect(world, "sparks", {0, 0, 0}, {0, 1, 0}) == game::NO_ENTITY);
}

TEST_CASE("Gameplay: a level request waits for the program and a switch keeps timers handlers and progress") {
    GameFixture f;
    int fired = 0;
    int loadedEvents = 0;
    game::after(f.world, 0.5, [&] { ++fired; });
    game::onEvent(f.world, "level.loaded", [&](game::EntityId) { ++loadedEvents; });
    game::setProgress(f.world, "coins", "7");
    f.world.create();
    f.world.create();

    game::setCurrentLevel(f.world, "project://scenes/a.scene");
    game::loadLevel(f.world, "scenes/b.scene");
    CHECK(f.world.stats().entities == 2); // nothing happens at the call
    CHECK(game::currentLevel(f.world) == "project://scenes/a.scene");

    std::string loaded;
    const game::LevelLoader missing{.exists = [](const std::string &) { return false; }, .load = [](const std::string &) { return true; }};
    CHECK_FALSE(game::applyLevelRequest(f.world, missing));
    CHECK(f.world.stats().entities == 2); // a level that is not there destroys nothing

    game::loadLevel(f.world, "scenes/b.scene");
    const game::LevelLoader loader{.exists = [](const std::string &) { return true; },
                                   .load = [&](const std::string &path) {
                                       loaded = path;
                                       CHECK(f.world.stats().entities == 0); // the old level is gone when the new one loads
                                       f.world.create();
                                       return true;
                                   }};
    CHECK(game::applyLevelRequest(f.world, loader));
    CHECK(loaded == "project://scenes/b.scene");
    CHECK(game::currentLevel(f.world) == "project://scenes/b.scene");
    CHECK(f.world.stats().entities == 1);
    CHECK(loadedEvents == 1);
    CHECK(game::progress(f.world, "coins") == "7");
    CHECK_FALSE(game::applyLevelRequest(f.world, loader)); // the request was taken
    f.ticks(6);
    CHECK(fired == 1); // the timer survived the switch
}
