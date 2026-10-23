// The physics world (Task 7.3): scenario tests with numeric assertions. No GPU, no window.
#include "stok/core/debug_draw.hpp"
#include "stok/core/frame_stats.hpp"
#include "stok/physics/physics_world.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <cstring>
#include <string>
#include <vector>

namespace {

using namespace stok;

constexpr float DT = 1.0f / 60.0f;

std::unique_ptr<PhysicsWorld> makeWorld(PhysicsConfig config = {}) {
    std::string error;
    auto world = PhysicsWorld::create(config, &error);
    REQUIRE_MESSAGE(world != nullptr, error);
    return world;
}

PhysicsBodyId make(PhysicsWorld &world, const PhysicsBodyDesc &desc) {
    std::string error;
    const PhysicsBodyId id = world.createBody(desc, &error);
    REQUIRE_MESSAGE(id.valid(), error);
    return id;
}

// a big static floor whose top face is at y = 0
PhysicsBodyId makeFloor(PhysicsWorld &world) {
    PhysicsBodyDesc floor;
    floor.type = PhysicsBodyType::Static;
    floor.shape = PhysicsShapeDesc::box({50.0f, 0.5f, 50.0f});
    floor.position = {0.0f, -0.5f, 0.0f};
    return make(world, floor);
}

PhysicsBodyDesc box(const glm::vec3 &position, float half = 0.5f) {
    PhysicsBodyDesc desc;
    desc.shape = PhysicsShapeDesc::box(glm::vec3(half));
    desc.position = position;
    return desc;
}

void run(PhysicsWorld &world, float seconds) {
    const int steps = static_cast<int>(std::lround(seconds / DT));
    for (int i = 0; i < steps; ++i) {
        REQUIRE(world.step(DT));
    }
}

// the scenario of the determinism test: a floor, a tower of three boxes and a sphere rolling into it
std::vector<float> scenario() {
    auto world = makeWorld();
    makeFloor(*world);
    std::vector<PhysicsBodyId> ids;
    for (int i = 0; i < 3; ++i) {
        ids.push_back(make(*world, box({0.0f, 0.5f + static_cast<float>(i) * 1.01f, 0.0f})));
    }
    PhysicsBodyDesc ball;
    ball.shape = PhysicsShapeDesc::sphere(0.4f);
    ball.position = {-4.0f, 0.4f, 0.1f};
    ball.linearVelocity = {5.0f, 0.0f, 0.0f};
    ids.push_back(make(*world, ball));
    run(*world, 4.0f);
    std::vector<float> out;
    for (const PhysicsBodyId id : ids) {
        const glm::vec3 p = world->position(id);
        const glm::quat q = world->rotation(id);
        out.insert(out.end(), {p.x, p.y, p.z, q.x, q.y, q.z, q.w});
    }
    return out;
}

} // namespace

TEST_CASE("Physics: a box dropped on the floor comes to rest on its surface") {
    auto world = makeWorld();
    makeFloor(*world);
    const PhysicsBodyId dropped = make(*world, box({0.0f, 5.0f, 0.0f}));
    CHECK(world->awake(dropped));
    run(*world, 4.0f);
    const glm::vec3 p = world->position(dropped);
    CHECK(std::abs(p.y - 0.5f) < 0.03f); // rests within the penetration slop (0.02 m)
    CHECK(std::abs(p.x) < 1e-3f);
    CHECK(std::abs(p.z) < 1e-3f);
    CHECK(glm::length(world->linearVelocity(dropped)) < 0.01f);
    CHECK_FALSE(world->awake(dropped)); // asleep after half a second of rest
    CHECK(world->stats().activeBodies == 0);
}

TEST_CASE("Physics: free fall follows the constant acceleration") {
    PhysicsConfig config;
    auto world = makeWorld(config);
    PhysicsBodyDesc ball;
    ball.shape = PhysicsShapeDesc::sphere(0.25f);
    ball.position = {0.0f, 100.0f, 0.0f};
    ball.linearDamping = 0.0f;
    const PhysicsBodyId id = make(*world, ball);
    run(*world, 2.0f); // 120 steps
    const glm::vec3 v = world->linearVelocity(id);
    CHECK(v.y == doctest::Approx(-9.81f * 2.0f).epsilon(0.001));
    // semi-implicit Euler: y = y0 - g * dt^2 * n (n + 1) / 2
    CHECK(world->position(id).y == doctest::Approx(100.0f - 9.81f * DT * DT * 120.0f * 121.0f / 2.0f).epsilon(0.001));
    world->setGravity({0.0f, 0.0f, 0.0f});
    CHECK(world->gravity() == glm::vec3(0.0f));
    const float before = world->position(id).y;
    run(*world, 1.0f);
    CHECK(world->position(id).y == doctest::Approx(before + v.y * 1.0f).epsilon(0.001)); // keeps its speed, no more acceleration
}

TEST_CASE("Physics: a stack of boxes stays standing") {
    auto world = makeWorld();
    makeFloor(*world);
    std::vector<PhysicsBodyId> ids;
    for (int i = 0; i < 6; ++i) {
        ids.push_back(make(*world, box({0.0f, 0.5f + static_cast<float>(i) * 1.0f, 0.0f})));
    }
    run(*world, 6.0f);
    for (size_t i = 0; i < ids.size(); ++i) {
        const glm::vec3 p = world->position(ids[i]);
        CAPTURE(i);
        CHECK(std::abs(p.x) < 0.03f); // the solver lets a tall stack drift a little sideways, a toppling stack is metres off
        CHECK(std::abs(p.z) < 0.03f);
        // each box sinks a little into the one below (slop 0.02 m), so the top of a 6 stack is within ~0.1 m of ideal
        CHECK(std::abs(p.y - (0.5f + static_cast<float>(i))) < 0.02f * static_cast<float>(i + 1) + 0.01f);
        CHECK(glm::length(world->linearVelocity(ids[i])) < 0.02f);
        const glm::quat q = world->rotation(ids[i]);
        CHECK(std::abs(q.w) > 0.9999f);
    }
}

TEST_CASE("Physics: the same scenario twice gives bit-identical results") {
    const std::vector<float> a = scenario();
    const std::vector<float> b = scenario();
    REQUIRE(a.size() == b.size());
    CHECK(std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0);
    // and it is a real simulation: the ball hit the tower, which is no longer exactly where it started
    REQUIRE(a.size() == 4 * 7);
    CHECK(a[3 * 7 + 0] != -4.0f); // the ball is body 3: its x started at -4
}

TEST_CASE("Physics: layers decide who collides") {
    PhysicsConfig config;
    config.layers = {{"ground", true, {"solid"}}, {"solid", false, {"solid"}}, {"ghost", false, {}}};
    auto world = makeWorld(config);
    CHECK(world->layerCount() == 3);
    CHECK(world->layersCollide("ground", "solid"));
    CHECK(world->layersCollide("solid", "ground")); // symmetric, named on one side only
    CHECK_FALSE(world->layersCollide("ghost", "ground"));
    CHECK_FALSE(world->layersCollide("ghost", "ghost"));
    CHECK_FALSE(world->layersCollide("nope", "ground"));

    PhysicsBodyDesc floor;
    floor.type = PhysicsBodyType::Static;
    floor.layer = "ground";
    floor.shape = PhysicsShapeDesc::box({50.0f, 0.5f, 50.0f});
    floor.position = {0.0f, -0.5f, 0.0f};
    make(*world, floor);

    PhysicsBodyDesc solid = box({0.0f, 3.0f, 0.0f});
    solid.layer = "solid";
    PhysicsBodyDesc ghost = box({5.0f, 3.0f, 0.0f});
    ghost.layer = "ghost";
    const PhysicsBodyId s = make(*world, solid);
    const PhysicsBodyId g = make(*world, ghost);
    run(*world, 4.0f);
    CHECK(std::abs(world->position(s).y - 0.5f) < 0.03f);
    CHECK(world->position(g).y < -20.0f); // fell through the ground and keeps falling
    CHECK(world->layerName(s) == "solid");

    // two solid boxes land on top of each other, a ghost dropped through them does not stop
    PhysicsBodyDesc upper = box({0.0f, 4.0f, 0.0f});
    upper.layer = "solid";
    const PhysicsBodyId u = make(*world, upper);
    run(*world, 3.0f);
    CHECK(std::abs(world->position(u).y - 1.5f) < 0.05f);
    // moving a body to another layer changes what it hits
    CHECK(world->setLayer(u, "ghost"));
    CHECK(world->layerName(u) == "ghost");
    run(*world, 3.0f);
    CHECK(world->position(u).y < -10.0f);
    CHECK_FALSE(world->setLayer(u, "ground")); // static layer for a moving body
    CHECK_FALSE(world->setLayer(u, "nope"));
}

TEST_CASE("Physics: a kinematic body pushes dynamic bodies and is not pushed back") {
    PhysicsConfig config;
    config.gravity = {0.0f, 0.0f, 0.0f};
    auto world = makeWorld(config);
    PhysicsBodyDesc wall = box({-3.0f, 0.0f, 0.0f});
    wall.type = PhysicsBodyType::Kinematic;
    const PhysicsBodyId wallId = make(*world, wall);
    const PhysicsBodyId crate = make(*world, box({-1.0f, 0.0f, 0.0f}));
    for (int i = 0; i < 120; ++i) { // 2 s at 1 m/s: the wall goes from x = -3 to -1
        const glm::vec3 target = world->position(wallId) + glm::vec3(DT, 0.0f, 0.0f);
        CHECK(world->moveKinematic(wallId, target, glm::quat(1, 0, 0, 0), DT));
        world->step(DT);
    }
    CHECK(world->position(wallId).x == doctest::Approx(-1.0f).epsilon(0.01));
    CHECK(world->position(crate).x > -0.2f); // the crate was pushed away from -1 (touching at about wall + 1)
    CHECK(world->position(wallId).x < world->position(crate).x);
    CHECK(world->setLinearVelocity(crate, {0, 0, 0}));
    CHECK_FALSE(world->moveKinematic(crate, {0, 0, 0}, glm::quat(1, 0, 0, 0), DT)); // dynamic
    CHECK(world->bodyType(wallId) == PhysicsBodyType::Kinematic);
}

TEST_CASE("Physics: impulses, forces and velocities move a dynamic body") {
    PhysicsConfig config;
    config.gravity = {0.0f, 0.0f, 0.0f};
    auto world = makeWorld(config);
    PhysicsBodyDesc desc = box({0.0f, 0.0f, 0.0f});
    desc.mass = 2.0f;
    desc.angularDamping = 0.0f;
    const PhysicsBodyId id = make(*world, desc);
    CHECK(world->addImpulse(id, {4.0f, 0.0f, 0.0f}));
    world->step(DT);
    CHECK(world->linearVelocity(id).x == doctest::Approx(2.0f).epsilon(0.001)); // 4 N*s / 2 kg
    CHECK(world->setLinearVelocity(id, {0, 0, 0}));
    CHECK(world->addForce(id, {0.0f, 10.0f, 0.0f}));
    world->step(DT);
    CHECK(world->linearVelocity(id).y == doctest::Approx(10.0f / 2.0f * DT).epsilon(0.001));
    CHECK(world->setAngularVelocity(id, {0.0f, 3.0f, 0.0f}));
    CHECK(world->angularVelocity(id).y == doctest::Approx(3.0f));
    CHECK(world->setPosition(id, {7, 8, 9}));
    CHECK(world->position(id) == glm::vec3(7, 8, 9));
    CHECK(world->setRotation(id, glm::angleAxis(glm::half_pi<float>(), glm::vec3(0, 1, 0))));
    CHECK(world->rotation(id).y == doctest::Approx(std::sqrt(0.5f)));
}

TEST_CASE("Physics: a destroyed body is refused everywhere and counts stay right") {
    auto world = makeWorld();
    const PhysicsBodyId a = make(*world, box({0, 5, 0}));
    const PhysicsBodyId b = make(*world, box({3, 5, 0}));
    CHECK(world->stats().bodies == 2);
    CHECK(world->alive(a));
    CHECK(world->destroyBody(a));
    CHECK_FALSE(world->destroyBody(a));
    CHECK_FALSE(world->alive(a));
    CHECK_FALSE(world->setPosition(a, {0, 0, 0}));
    CHECK_FALSE(world->addImpulse(a, {1, 0, 0}));
    CHECK(world->position(a) == glm::vec3(0.0f));
    CHECK_FALSE(world->bodyType(a).has_value());
    CHECK_FALSE(world->awake(a));
    CHECK(world->layerName(a).empty());
    CHECK_FALSE(world->destroyBody(PhysicsBodyId{}));
    run(*world, 0.5f);
    CHECK(world->alive(b));
    const PhysicsStats stats = world->stats();
    CHECK(stats.bodies == 1);
    CHECK(stats.bodiesCreated == 2);
    CHECK(stats.bodiesDestroyed == 1);
    CHECK(stats.steps == 30);
    // a new body never answers to the old id
    const PhysicsBodyId c = make(*world, box({0, 5, 0}));
    CHECK_FALSE(world->alive(a));
    CHECK(world->alive(c));
}

TEST_CASE("Physics: bad input is refused with a message") {
    std::string error;
    PhysicsConfig bad;
    bad.layers = {{"a", false, {"missing"}}};
    CHECK(PhysicsWorld::create(bad, &error) == nullptr);
    CHECK(error.find("unknown layer \"missing\"") != std::string::npos);
    bad.layers = {{"a", false, {}}, {"a", false, {}}};
    CHECK(PhysicsWorld::create(bad, &error) == nullptr);
    CHECK(error.find("defined twice") != std::string::npos);
    bad.layers.assign(17, PhysicsLayerDesc{});
    for (size_t i = 0; i < bad.layers.size(); ++i) {
        bad.layers[i].name = "l" + std::to_string(i);
    }
    CHECK(PhysicsWorld::create(bad, &error) == nullptr);
    CHECK(error.find("at most 16") != std::string::npos);
    PhysicsConfig zero;
    zero.maxBodies = 0;
    CHECK(PhysicsWorld::create(zero, &error) == nullptr);

    auto world = makeWorld();
    PhysicsBodyDesc desc = box({0, 0, 0});
    desc.shape.halfExtents = {0.5f, 0.0f, 0.5f};
    CHECK_FALSE(world->createBody(desc, &error).valid());
    CHECK(error.find("half extents") != std::string::npos);
    desc = box({0, 0, 0});
    desc.position = {NAN, 0, 0};
    CHECK_FALSE(world->createBody(desc, &error).valid());
    desc = box({0, 0, 0});
    desc.layer = "nope";
    CHECK_FALSE(world->createBody(desc, &error).valid());
    CHECK(error.find("unknown layer \"nope\"") != std::string::npos);
    desc = box({0, 0, 0});
    desc.layer = "static"; // a dynamic body in the static layer
    CHECK_FALSE(world->createBody(desc, &error).valid());
    CHECK(error.find("static layer") != std::string::npos);
    desc = box({0, 0, 0});
    desc.type = PhysicsBodyType::Static;
    desc.layer = "dynamic";
    CHECK_FALSE(world->createBody(desc, &error).valid());
    desc = box({0, 0, 0});
    desc.mass = -1.0f;
    CHECK_FALSE(world->createBody(desc, &error).valid());
    desc = {};
    desc.shape = PhysicsShapeDesc::capsule(0.0f, 1.0f);
    CHECK_FALSE(world->createBody(desc, &error).valid());
    CHECK(world->stats().bodies == 0);
    CHECK_FALSE(world->step(0.0f));
    CHECK_FALSE(world->step(-1.0f));
    CHECK_FALSE(world->step(NAN));
    CHECK_FALSE(world->step(1.0f));
    CHECK(world->stats().steps == 0);

    PhysicsConfig tiny;
    tiny.maxBodies = 2;
    auto small = makeWorld(tiny);
    make(*small, box({0, 0, 0}));
    make(*small, box({3, 0, 0}));
    CHECK_FALSE(small->createBody(box({6, 0, 0}), &error).valid());
    CHECK(error.find("full") != std::string::npos);
}

TEST_CASE("Physics: spheres and capsules rest at the right height") {
    auto world = makeWorld();
    makeFloor(*world);
    PhysicsBodyDesc ball;
    ball.shape = PhysicsShapeDesc::sphere(0.3f);
    ball.position = {0.0f, 2.0f, 0.0f};
    ball.allowSleeping = false;
    ball.friction = 1.0f;
    const PhysicsBodyId s = make(*world, ball);
    PhysicsBodyDesc cap;
    cap.shape = PhysicsShapeDesc::capsule(0.3f, 0.6f); // 1.5 m tall
    cap.position = {4.0f, 2.0f, 0.0f};
    const PhysicsBodyId c = make(*world, cap);
    run(*world, 4.0f);
    CHECK(std::abs(world->position(s).y - 0.3f) < 0.03f);
    CHECK(std::abs(world->position(c).y - 0.9f) < 0.03f);   // radius + halfHeight above the floor when standing upright
    CHECK(world->awake(s)); // allowSleeping = false
}

TEST_CASE("Physics: stats, user data and the debug outlines") {
    auto world = makeWorld();
    makeFloor(*world);
    PhysicsBodyDesc desc = box({0, 2, 0});
    desc.userData = 0xABCDEF0123ull;
    const PhysicsBodyId id = make(*world, desc);
    PhysicsBodyDesc ball;
    ball.shape = PhysicsShapeDesc::sphere(0.5f);
    ball.position = {3, 2, 0};
    make(*world, ball);
    PhysicsBodyDesc cap;
    cap.shape = PhysicsShapeDesc::capsule(0.3f, 0.5f);
    cap.position = {-3, 2, 0};
    make(*world, cap);
    CHECK(world->userData(id) == 0xABCDEF0123ull);
    run(*world, 0.1f);

    DebugDraw draw;
    world->debugDraw(draw, DebugDepth::Test);
    // floor box 12 + box 12 + sphere 16*3 + capsule 16*4+4
    CHECK(draw.lineCount() == 12 + 12 + 48 + 68);
    FrameStats frame;
    world->reportStats(frame);
    CHECK(frame.counters().at("physics.bodies") == 4);
    CHECK(frame.counters().at("physics.steps") == 6);
    CHECK(frame.counters().at("physics.activeBodies") == 3);
    CHECK(frame.counters().at("physics.updateErrors") == 0);
}

TEST_CASE("Physics: raycast hits known geometry with distance normal and surface") {
    PhysicsConfig config;
    config.surfaces = {"default", "stone", "wood"};
    auto world = makeWorld(config);
    PhysicsBodyDesc floor;
    floor.type = PhysicsBodyType::Static;
    floor.shape = PhysicsShapeDesc::box({50.0f, 0.5f, 50.0f});
    floor.position = {0.0f, -0.5f, 0.0f};
    floor.surface = "stone";
    floor.userData = 7;
    const PhysicsBodyId floorId = make(*world, floor);
    PhysicsBodyDesc crate = box({5.0f, 1.0f, 0.0f}); // x 4.5..5.5, y 0.5..1.5
    crate.type = PhysicsBodyType::Static;
    crate.layer = "static";
    crate.surface = "wood";
    const PhysicsBodyId crateId = make(*world, crate);

    const auto down = world->raycast({0.0f, 10.0f, 0.0f}, {0.0f, -1.0f, 0.0f}, 100.0f);
    REQUIRE(down.has_value());
    CHECK(down->body == floorId);
    CHECK(down->distance == doctest::Approx(10.0f).epsilon(1e-4));
    CHECK(down->position.y == doctest::Approx(0.0f).epsilon(1e-3));
    CHECK(down->normal.y == doctest::Approx(1.0f));
    CHECK(world->surfaceName(down->surface) == "stone");
    CHECK(down->userData == 7);

    // a non-unit direction is normalised; the crate's -x face has the normal (-1, 0, 0)
    const auto side = world->raycast({0.0f, 1.0f, 0.0f}, {3.0f, 0.0f, 0.0f}, 100.0f);
    REQUIRE(side.has_value());
    CHECK(side->body == crateId);
    CHECK(side->distance == doctest::Approx(4.5f).epsilon(1e-4));
    CHECK(side->normal.x == doctest::Approx(-1.0f));
    CHECK(world->surfaceName(side->surface) == "wood");

    CHECK_FALSE(world->raycast({0.0f, 1.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, 4.0f).has_value());     // too short
    CHECK_FALSE(world->raycast({0.0f, 10.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, 100.0f).has_value()); // away from everything
}

TEST_CASE("Physics: raycast against a sphere and a capsule") {
    auto world = makeWorld();
    PhysicsBodyDesc ball;
    ball.type = PhysicsBodyType::Kinematic;
    ball.layer = "dynamic";
    ball.shape = PhysicsShapeDesc::sphere(1.0f);
    ball.position = {0.0f, 0.0f, 10.0f};
    const PhysicsBodyId ballId = make(*world, ball);
    const auto hit = world->raycast({0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, 50.0f);
    REQUIRE(hit.has_value());
    CHECK(hit->body == ballId);
    CHECK(hit->distance == doctest::Approx(9.0f).epsilon(1e-4));
    CHECK(hit->normal.z == doctest::Approx(-1.0f));

    PhysicsBodyDesc cap;
    cap.type = PhysicsBodyType::Kinematic;
    cap.layer = "dynamic";
    cap.shape = PhysicsShapeDesc::capsule(0.5f, 1.0f); // radius 0.5, half height of the cylinder part 1
    cap.position = {10.0f, 0.0f, 0.0f};
    make(*world, cap);
    const auto side = world->raycast({0.0f, 0.5f, 0.0f}, {1.0f, 0.0f, 0.0f}, 50.0f);
    REQUIRE(side.has_value());
    CHECK(side->distance == doctest::Approx(9.5f).epsilon(1e-3));
    const auto top = world->raycast({10.0f, 5.0f, 0.0f}, {0.0f, -1.0f, 0.0f}, 50.0f);
    REQUIRE(top.has_value());
    CHECK(top->distance == doctest::Approx(3.5f).epsilon(1e-3)); // top of the capsule at 1 + 0.5
    CHECK(top->normal.y == doctest::Approx(1.0f).epsilon(1e-3));
}

TEST_CASE("Physics: query filters by layer mask and ignored body") {
    auto world = makeWorld();
    PhysicsBodyDesc wall;
    wall.type = PhysicsBodyType::Static;
    wall.shape = PhysicsShapeDesc::box({0.5f, 2.0f, 2.0f});
    wall.position = {10.0f, 0.0f, 0.0f};
    const PhysicsBodyId wallId = make(*world, wall);
    PhysicsBodyDesc front = box({5.0f, 0.0f, 0.0f});
    front.type = PhysicsBodyType::Kinematic;
    front.layer = "trigger";
    const PhysicsBodyId frontId = make(*world, front);

    const glm::vec3 origin(0.0f), dir(1.0f, 0.0f, 0.0f);
    CHECK(world->raycast(origin, dir, 50.0f)->body == frontId);

    PhysicsQueryFilter noTriggers;
    noTriggers.layerMask = *world->layerMask({"static", "dynamic", "character"});
    CHECK(world->raycast(origin, dir, 50.0f, noTriggers)->body == wallId);

    PhysicsQueryFilter ignoreFront;
    ignoreFront.ignore = frontId;
    CHECK(world->raycast(origin, dir, 50.0f, ignoreFront)->body == wallId);

    PhysicsQueryFilter none;
    none.layerMask = 0;
    CHECK_FALSE(world->raycast(origin, dir, 50.0f, none).has_value());
    CHECK_FALSE(world->layerMask({"static", "nonsense"}).has_value());
    CHECK(*world->layerMask({"static"}) == (1u << *world->layerIndex("static")));
}

TEST_CASE("Physics: raycastAll returns each body once closest first") {
    auto world = makeWorld();
    std::vector<PhysicsBodyId> ids;
    for (int i = 0; i < 3; ++i) {
        PhysicsBodyDesc d = box({4.0f + 4.0f * static_cast<float>(i), 0.0f, 0.0f});
        d.type = PhysicsBodyType::Static;
        d.layer = "static";
        ids.push_back(make(*world, d));
    }
    const auto hits = world->raycastAll({0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, 100.0f);
    REQUIRE(hits.size() == 3);
    for (size_t i = 0; i < 3; ++i) {
        CHECK(hits[i].body == ids[i]);
        CHECK(hits[i].distance == doctest::Approx(3.5f + 4.0f * static_cast<float>(i)).epsilon(1e-4));
    }
    CHECK(world->raycastAll({0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, 100.0f, {}, 2).size() == 2);
    CHECK(world->raycastAll({0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, 8.0f).size() == 2);
    CHECK(world->raycastAll({0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, 100.0f, {}, 0).empty());
}

TEST_CASE("Physics: sphereCast stops at the first body it touches") {
    auto world = makeWorld();
    PhysicsBodyDesc wall;
    wall.type = PhysicsBodyType::Static;
    wall.shape = PhysicsShapeDesc::box({0.5f, 5.0f, 5.0f});
    wall.position = {10.0f, 0.0f, 0.0f}; // -x face at 9.5
    const PhysicsBodyId wallId = make(*world, wall);
    const auto hit = world->sphereCast({0.0f, 0.0f, 0.0f}, 0.5f, {1.0f, 0.0f, 0.0f}, 50.0f);
    REQUIRE(hit.has_value());
    CHECK(hit->body == wallId);
    CHECK(hit->distance == doctest::Approx(9.0f).epsilon(1e-3)); // centre stops one radius before the face
    CHECK(hit->position.x == doctest::Approx(9.5f).epsilon(1e-3));
    CHECK(hit->normal.x == doctest::Approx(-1.0f).epsilon(1e-3));
    // a ray at the same height misses a thin post that a fat sphere still catches
    PhysicsBodyDesc post;
    post.type = PhysicsBodyType::Static;
    post.shape = PhysicsShapeDesc::box({0.25f, 5.0f, 0.25f});
    post.position = {3.0f, 0.0f, 0.4f};
    const PhysicsBodyId postId = make(*world, post);
    PhysicsQueryFilter skipWall;
    skipWall.ignore = wallId;
    CHECK_FALSE(world->raycast({0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, 50.0f, skipWall).has_value());
    const auto fat = world->sphereCast({0.0f, 0.0f, 0.0f}, 0.5f, {1.0f, 0.0f, 0.0f}, 50.0f, skipWall);
    REQUIRE(fat.has_value());
    CHECK(fat->body == postId);
}

TEST_CASE("Physics: overlap queries find bodies once and honour filters") {
    auto world = makeWorld();
    const PhysicsBodyId a = make(*world, box({0.0f, 0.0f, 0.0f}));
    PhysicsBodyDesc bd = box({1.5f, 0.0f, 0.0f});
    bd.type = PhysicsBodyType::Kinematic;
    const PhysicsBodyId b = make(*world, bd);
    PhysicsBodyDesc far = box({20.0f, 0.0f, 0.0f});
    far.type = PhysicsBodyType::Kinematic;
    make(*world, far);

    auto both = world->overlapSphere({0.75f, 0.0f, 0.0f}, 0.5f);
    std::sort(both.begin(), both.end(), [](PhysicsBodyId x, PhysicsBodyId y) { return x.value < y.value; });
    std::vector<PhysicsBodyId> expected{a, b};
    std::sort(expected.begin(), expected.end(), [](PhysicsBodyId x, PhysicsBodyId y) { return x.value < y.value; });
    REQUIRE(both.size() == 2);
    CHECK(both[0] == expected[0]);
    CHECK(both[1] == expected[1]);

    PhysicsQueryFilter ignoreA;
    ignoreA.ignore = a;
    const auto onlyB = world->overlapSphere({0.75f, 0.0f, 0.0f}, 0.5f, ignoreA);
    REQUIRE(onlyB.size() == 1);
    CHECK(onlyB[0] == b);

    CHECK(world->overlapSphere({0.0f, 10.0f, 0.0f}, 1.0f).empty());
    // the far box spans x 19.5..20.5 and z -0.5..0.5; a box rotated 45 degrees about y reaches 0.5 * sqrt(2) = 0.707 along z
    const glm::quat rot = glm::angleAxis(glm::radians(45.0f), glm::vec3(0, 1, 0));
    CHECK(world->overlapBox({20.0f, 0.0f, 1.3f}, {0.5f, 0.5f, 0.5f}, rot).empty());
    CHECK(world->overlapBox({20.0f, 0.0f, 1.1f}, {0.5f, 0.5f, 0.5f}, rot).size() == 1);
}

TEST_CASE("Physics: surfaces can be changed and bad query input hits nothing") {
    PhysicsConfig config;
    config.surfaces = {"default", "metal"};
    auto world = makeWorld(config);
    const PhysicsBodyId id = make(*world, box({0.0f, 0.0f, 5.0f}));
    CHECK(world->surfaceCount() == 2);
    CHECK(world->surface(id) == 0);
    CHECK(world->setSurface(id, "metal"));
    CHECK(world->surfaceName(world->surface(id)) == "metal");
    CHECK_FALSE(world->setSurface(id, "glass"));
    CHECK_FALSE(world->setSurface(PhysicsBodyId{}, "metal"));
    CHECK(world->surfaceName(99).empty());
    CHECK(*world->surfaceIndex("metal") == 1);
    CHECK_FALSE(world->surfaceIndex("glass").has_value());

    PhysicsBodyDesc bad = box({0.0f, 0.0f, 0.0f});
    bad.surface = "glass";
    std::string error;
    CHECK_FALSE(world->createBody(bad, &error).valid());
    CHECK(error.find("glass") != std::string::npos);

    PhysicsConfig dup;
    dup.surfaces = {"a", "a"};
    CHECK(PhysicsWorld::create(dup, &error) == nullptr);

    const float nan = std::numeric_limits<float>::quiet_NaN();
    CHECK_FALSE(world->raycast({0, 0, 0}, {0, 0, 0}, 10.0f).has_value());
    CHECK_FALSE(world->raycast({0, 0, 0}, {0, 0, 1}, 0.0f).has_value());
    CHECK_FALSE(world->raycast({nan, 0, 0}, {0, 0, 1}, 10.0f).has_value());
    CHECK_FALSE(world->raycast({0, 0, 0}, {0, 0, 1}, nan).has_value());
    CHECK_FALSE(world->sphereCast({0, 0, 0}, 0.0f, {0, 0, 1}, 10.0f).has_value());
    CHECK(world->overlapSphere({0, 0, 5}, -1.0f).empty());
    CHECK(world->overlapBox({0, 0, 5}, {0, 1, 1}, glm::quat(1, 0, 0, 0)).empty());

    FrameStats frame;
    world->reportStats(frame);
    CHECK(frame.counters().at("physics.queries") == 0);
    CHECK(world->raycast({0, 0, 0}, {0, 0, 1}, 10.0f).has_value());
    world->reportStats(frame);
    CHECK(frame.counters().at("physics.queries") == 1);
    CHECK(frame.counters().at("physics.queryHits") == 1);
}

namespace {

std::vector<PhysicsContactEvent> collect(PhysicsWorld &world, float seconds) {
    std::vector<PhysicsContactEvent> all;
    const int steps = static_cast<int>(std::lround(seconds / DT));
    for (int i = 0; i < steps; ++i) {
        REQUIRE(world.step(DT));
        for (const PhysicsContactEvent &ev : world.contactEvents()) {
            all.push_back(ev);
        }
    }
    return all;
}

PhysicsBodyDesc zone(const glm::vec3 &position, float half) {
    PhysicsBodyDesc desc;
    desc.type = PhysicsBodyType::Kinematic;
    desc.layer = "trigger";
    desc.sensor = true;
    desc.shape = PhysicsShapeDesc::box(glm::vec3(half));
    desc.position = position;
    desc.userData = 100;
    return desc;
}

} // namespace

TEST_CASE("Physics: a sensor reports a falling box entering and leaving once and does not block it") {
    auto world = makeWorld();
    const PhysicsBodyId sensor = make(*world, zone({0.0f, 0.0f, 0.0f}, 1.0f)); // y -1..1
    PhysicsBodyDesc falling = box({0.0f, 4.0f, 0.0f});
    falling.userData = 5;
    const PhysicsBodyId body = make(*world, falling);

    const std::vector<PhysicsContactEvent> events = collect(*world, 2.0f);
    REQUIRE(events.size() == 2);
    CHECK(events[0].kind == PhysicsContactKind::Begin);
    CHECK(events[0].sensor);
    CHECK(events[0].a == sensor);
    CHECK(events[0].b == body);
    CHECK(events[0].userDataA == 100);
    CHECK(events[0].userDataB == 5);
    CHECK(events[1].kind == PhysicsContactKind::End);
    CHECK(events[1].a == sensor);
    CHECK(events[1].b == body);
    CHECK(events[1].userDataB == 5);
    CHECK(world->position(body).y < -3.0f); // fell straight through
    CHECK(world->touching(sensor).empty());
}

TEST_CASE("Physics: touching lists what is inside a sensor and a destroyed body ends its contact in the next step") {
    PhysicsConfig config;
    config.gravity = {0.0f, 0.0f, 0.0f};
    auto world = makeWorld(config);
    const PhysicsBodyId sensor = make(*world, zone({0.0f, 0.0f, 0.0f}, 2.0f));
    const PhysicsBodyId inside = make(*world, box({0.0f, 0.0f, 0.0f}));
    const PhysicsBodyId outside = make(*world, box({10.0f, 0.0f, 0.0f}));
    auto events = collect(*world, 0.1f);
    REQUIRE(events.size() == 1);
    CHECK(events[0].b == inside);
    const std::vector<PhysicsBodyId> in = world->touching(sensor);
    REQUIRE(in.size() == 1);
    CHECK(in[0] == inside);
    CHECK(world->touching(inside).size() == 1);
    CHECK(world->touching(outside).empty());

    CHECK(world->destroyBody(inside));
    events = collect(*world, 0.1f);
    REQUIRE(events.size() == 1);
    CHECK(events[0].kind == PhysicsContactKind::End);
    CHECK(events[0].userDataB == 0);
    CHECK(events[0].b == inside);
    CHECK(world->touching(sensor).empty());
}

TEST_CASE("Physics: a moved kinematic body enters and leaves a static sensor") {
    PhysicsConfig config;
    config.layers = {{"world", true, {"mover"}}, {"mover", false, {"world"}}};
    auto world = makeWorld(config);
    PhysicsBodyDesc z;
    z.type = PhysicsBodyType::Static;
    z.layer = "world";
    z.sensor = true;
    z.shape = PhysicsShapeDesc::box({1.0f, 1.0f, 1.0f});
    z.position = {10.0f, 0.0f, 0.0f};
    const PhysicsBodyId sensor = make(*world, z);
    PhysicsBodyDesc m = box({0.0f, 0.0f, 0.0f});
    m.type = PhysicsBodyType::Kinematic;
    m.layer = "mover";
    const PhysicsBodyId mover = make(*world, m);

    int begins = 0, ends = 0;
    for (int i = 0; i < 180; ++i) { // 3 s at 5 m/s: x 0 -> 15
        const float x = 5.0f * DT * static_cast<float>(i + 1);
        world->moveKinematic(mover, {x, 0.0f, 0.0f}, glm::quat(1, 0, 0, 0), DT);
        world->step(DT);
        for (const PhysicsContactEvent &ev : world->contactEvents()) {
            CHECK(ev.a == sensor);
            CHECK(ev.b == mover);
            if (ev.kind == PhysicsContactKind::Begin) {
                ++begins;
                CHECK(x > 8.0f); // box half 0.5 + sensor half 1 = touches from x = 8.5
                CHECK(x < 8.9f);
            } else {
                ++ends;
                CHECK(x > 11.5f);
            }
        }
    }
    CHECK(begins == 1);
    CHECK(ends == 1);
}

TEST_CASE("Physics: solid contacts report only for bodies that ask and carry position and normal") {
    for (const bool ask : {false, true}) {
        auto world = makeWorld();
        const PhysicsBodyId floor = makeFloor(*world);
        PhysicsBodyDesc d = box({0.0f, 1.0f, 0.0f});
        d.contactEvents = ask;
        d.userData = 9;
        const PhysicsBodyId body = make(*world, d);
        const std::vector<PhysicsContactEvent> events = collect(*world, 0.45f); // before the box falls asleep
        if (!ask) {
            CHECK(events.empty());
            continue;
        }
        REQUIRE_FALSE(events.empty());
        const PhysicsContactEvent &first = events.front();
        CHECK(first.kind == PhysicsContactKind::Begin);
        CHECK_FALSE(first.sensor);
        CHECK(((first.a == floor && first.b == body) || (first.a == body && first.b == floor)));
        const float expectedY = first.a == floor ? 1.0f : -1.0f; // normal points from a to b
        CHECK(first.normal.y == doctest::Approx(expectedY).epsilon(1e-3));
        CHECK(first.position.y == doctest::Approx(0.0f).epsilon(0.05));
        CHECK(world->touching(body).size() == 1);
    }
}

TEST_CASE("Physics: contact events are identical in two runs and rejected for a dynamic sensor") {
    auto runOnce = [] {
        auto world = makeWorld();
        make(*world, zone({0.0f, 0.0f, 0.0f}, 1.0f));
        for (int i = 0; i < 4; ++i) {
            make(*world, box({0.3f * static_cast<float>(i), 3.0f + 1.5f * static_cast<float>(i), 0.1f * static_cast<float>(i)}));
        }
        std::vector<std::string> log;
        const int steps = 180;
        for (int i = 0; i < steps; ++i) {
            world->step(DT);
            for (const PhysicsContactEvent &ev : world->contactEvents()) {
                log.push_back(std::to_string(i) + ":" + std::to_string(static_cast<int>(ev.kind)) + ":" + std::to_string(ev.a.value) + ":" + std::to_string(ev.b.value));
            }
        }
        return log;
    };
    const std::vector<std::string> first = runOnce();
    CHECK(first.size() == 8);
    CHECK(first == runOnce());

    auto world = makeWorld();
    PhysicsBodyDesc bad = box({0.0f, 0.0f, 0.0f});
    bad.sensor = true; // Dynamic
    std::string error;
    CHECK_FALSE(world->createBody(bad, &error).valid());
    CHECK(error.find("sensor") != std::string::npos);

    FrameStats frame;
    world->reportStats(frame);
    CHECK(frame.counters().at("physics.contactBegins") == 0);
    CHECK(frame.counters().at("physics.touchingPairs") == 0);
}
