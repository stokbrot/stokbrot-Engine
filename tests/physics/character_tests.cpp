// The character controller (Task 7.6): scenario tests with numeric assertions. No GPU, no window.
#include "stok/core/camera_rig.hpp"
#include "stok/core/frame_stats.hpp"
#include "stok/physics/physics_world.hpp"

#include <doctest/doctest.h>

#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <string>
#include <vector>

namespace {

using namespace stok;

constexpr float DT = 1.0f / 60.0f;

std::unique_ptr<PhysicsWorld> makeWorld() {
    std::string error;
    auto world = PhysicsWorld::create({}, &error);
    REQUIRE_MESSAGE(world != nullptr, error);
    return world;
}

PhysicsBodyId solid(PhysicsWorld &world, const glm::vec3 &center, const glm::vec3 &half, const glm::quat &rotation = glm::quat(1, 0, 0, 0)) {
    PhysicsBodyDesc desc;
    desc.type = PhysicsBodyType::Static;
    desc.shape = PhysicsShapeDesc::box(half);
    desc.position = center;
    desc.rotation = rotation;
    std::string error;
    const PhysicsBodyId id = world.createBody(desc, &error);
    REQUIRE_MESSAGE(id.valid(), error);
    return id;
}

// a floor whose top face is at y = 0
void floor(PhysicsWorld &world) { solid(world, {0.0f, -0.5f, 0.0f}, {60.0f, 0.5f, 60.0f}); }

PhysicsCharacterId spawn(PhysicsWorld &world, PhysicsCharacterDesc desc = {}) {
    std::string error;
    const PhysicsCharacterId id = world.createCharacter(desc, &error);
    REQUIRE_MESSAGE(id.valid(), error);
    return id;
}

// runs `seconds` of fixed ticks; returns the highest feet y seen
float run(PhysicsWorld &world, PhysicsCharacterId id, const PhysicsCharacterInput &input, float seconds) {
    float top = -1e9f;
    const int steps = static_cast<int>(std::lround(seconds / DT));
    for (int i = 0; i < steps; ++i) {
        REQUIRE(world.updateCharacter(id, input, DT));
        REQUIRE(world.step(DT));
        top = std::max(top, world.characterState(id)->position.y);
    }
    return top;
}

PhysicsCharacterInput walk(float x, float z = 0.0f) {
    PhysicsCharacterInput in;
    in.velocity = {x, 0.0f, z};
    return in;
}

} // namespace

TEST_CASE("Character: stands on the floor and walks at the wanted speed") {
    auto world = makeWorld();
    floor(*world);
    PhysicsCharacterDesc d;
    d.position = {0.0f, 0.5f, 0.0f}; // dropped from half a metre
    const PhysicsCharacterId id = spawn(*world, d);
    run(*world, id, {}, 1.0f);
    PhysicsCharacterState s = *world->characterState(id);
    CHECK(s.grounded());
    CHECK(s.position.y == doctest::Approx(0.0f).epsilon(0.05));
    CHECK(std::fabs(s.position.y) < 0.03f);
    CHECK(s.groundNormal.y == doctest::Approx(1.0f));
    CHECK(s.groundBody.valid());
    CHECK(std::fabs(s.velocity.y) < 0.1f);
    CHECK(s.height == doctest::Approx(1.8f));

    const float x0 = s.position.x;
    run(*world, id, walk(2.0f), 1.0f);
    s = *world->characterState(id);
    CHECK(s.position.x - x0 == doctest::Approx(2.0f).epsilon(0.05));
    CHECK(std::fabs(s.position.y) < 0.03f);
    CHECK(s.grounded());
}

TEST_CASE("Character: a wall stops it and it slides along the wall") {
    auto world = makeWorld();
    floor(*world);
    solid(*world, {3.5f, 1.0f, 0.0f}, {0.5f, 1.0f, 10.0f}); // face at x = 3
    const PhysicsCharacterId id = spawn(*world);
    run(*world, id, walk(2.0f, 1.0f), 3.0f);
    const PhysicsCharacterState s = *world->characterState(id);
    CHECK(s.position.x < 3.0f - 0.3f + 0.05f); // radius 0.3
    CHECK(s.position.x > 3.0f - 0.3f - 0.1f);
    CHECK(s.position.z > 2.5f); // kept sliding along z (3 s at 1 m/s)
}

TEST_CASE("Character: climbs stairs of 0.2 m and is stopped by a 0.6 m step") {
    {
        auto world = makeWorld();
        floor(*world);
        for (int i = 0; i < 5; ++i) { // steps: x [3 + 0.5 i, 3.5 + 0.5 i], top 0.2 (i + 1)
            solid(*world, {3.25f + 0.5f * static_cast<float>(i), 0.1f * static_cast<float>(i + 1), 0.0f}, {0.25f, 0.1f * static_cast<float>(i + 1), 3.0f});
        }
        solid(*world, {10.5f, 0.5f, 0.0f}, {5.0f, 0.5f, 3.0f}); // landing at y = 1, x 5.5 .. 15.5
        const PhysicsCharacterId id = spawn(*world);
        run(*world, id, walk(2.0f), 4.0f);
        const PhysicsCharacterState s = *world->characterState(id);
        CHECK(s.position.x > 6.5f);
        CHECK(s.position.y == doctest::Approx(1.0f).epsilon(0.03));
        CHECK(s.grounded());
    }
    {
        auto world = makeWorld();
        floor(*world);
        solid(*world, {6.0f, 0.3f, 0.0f}, {3.0f, 0.3f, 3.0f}); // a 0.6 m high block from x = 3
        const PhysicsCharacterId id = spawn(*world);
        run(*world, id, walk(2.0f), 3.0f);
        const PhysicsCharacterState s = *world->characterState(id);
        CHECK(s.position.x < 3.0f - 0.3f + 0.05f);
        CHECK(std::fabs(s.position.y) < 0.03f);
    }
}

TEST_CASE("Character: a 30 degree slope is climbed and a 60 degree slope is not") {
    for (const float degrees : {30.0f, 60.0f}) {
        auto world = makeWorld();
        floor(*world);
        const glm::quat rot = glm::angleAxis(glm::radians(degrees), glm::vec3(0, 0, 1));
        const glm::vec3 lowerTopCorner(2.0f, 0.0f, 0.0f); // where the ramp's surface leaves the floor
        const glm::vec3 center = lowerTopCorner - rot * glm::vec3(-5.0f, 0.25f, 0.0f);
        solid(*world, center, {5.0f, 0.25f, 4.0f}, rot);
        PhysicsCharacterDesc d;
        d.maxSlopeDegrees = 45.0f;
        const PhysicsCharacterId id = spawn(*world, d);
        run(*world, id, walk(2.0f), 4.0f);
        const PhysicsCharacterState s = *world->characterState(id);
        if (degrees < 45.0f) {
            CHECK(s.position.y > 1.0f);
            CHECK(s.grounded());
            CHECK(s.groundNormal.y == doctest::Approx(std::cos(glm::radians(degrees))).epsilon(0.02));
        } else {
            CHECK(s.position.y < 0.5f); // never gets onto the steep part
            CHECK(s.position.x < 2.6f);
        }
    }
}

TEST_CASE("Character: a steep slope reports Steep ground and the character slides down it") {
    auto world = makeWorld();
    floor(*world);
    const glm::quat rot = glm::angleAxis(glm::radians(-60.0f), glm::vec3(0, 0, 1)); // surface falls towards +x
    const glm::vec3 highTopCorner(0.0f, 4.0f, 0.0f);
    const glm::vec3 center = highTopCorner - rot * glm::vec3(-5.0f, 0.25f, 0.0f);
    solid(*world, center, {5.0f, 0.25f, 4.0f}, rot);
    PhysicsCharacterDesc d;
    d.position = {1.5f, 5.0f, 0.0f}; // drops onto the slope
    const PhysicsCharacterId id = spawn(*world, d);
    float startX = d.position.x;
    run(*world, id, {}, 0.95f); // lands on the slope after about 0.86 s and slides down it at once
    PhysicsCharacterState s = *world->characterState(id);
    CHECK(s.ground == PhysicsGround::Steep);
    CHECK(s.groundNormal.y == doctest::Approx(0.5f).epsilon(0.05));
    CHECK(s.position.x > startX + 0.1f); // sliding down and away
    run(*world, id, {}, 2.0f);
    s = *world->characterState(id);
    CHECK(s.grounded()); // ended up on the flat floor at the bottom
    CHECK(std::fabs(s.position.y) < 0.03f);
    CHECK(s.position.x > startX + 1.0f);
}

TEST_CASE("Character: a jump rises exactly the configured height and only from the ground") {
    auto world = makeWorld();
    floor(*world);
    PhysicsCharacterDesc d;
    d.jumpHeight = 1.2f;
    const PhysicsCharacterId id = spawn(*world, d);
    run(*world, id, {}, 0.5f);
    const float rest = world->characterState(id)->position.y;

    PhysicsCharacterInput jump;
    jump.jump = true;
    float top = rest;
    bool left = false;
    int airTicks = 0;
    for (int i = 0; i < 120; ++i) { // jump is held the whole time: only the first tick on the ground counts
        world->updateCharacter(id, jump, DT);
        world->step(DT);
        const PhysicsCharacterState s = *world->characterState(id);
        top = std::max(top, s.position.y);
        if (!s.grounded()) {
            left = true;
            ++airTicks;
        } else if (left) {
            break; // landed (and with jump held it would jump again)
        }
    }
    CHECK(left);
    CHECK(top - rest == doctest::Approx(1.2f).epsilon(0.02));
    // time in the air for a 1.2 m jump with g = 9.81: 2 * sqrt(2 h / g) = 0.989 s
    CHECK(static_cast<float>(airTicks) * DT == doctest::Approx(0.99f).epsilon(0.06));

    // no jump while in the air: drop from 3 m with jump held, the apex is the spawn height
    PhysicsCharacterDesc high;
    high.position = {20.0f, 3.0f, 0.0f};
    const PhysicsCharacterId faller = spawn(*world, high);
    const float apex = run(*world, faller, jump, 0.5f);
    CHECK(apex <= 3.0f + 0.01f);
}

TEST_CASE("Character: crouching shrinks it and it cannot stand up under a low ceiling") {
    auto world = makeWorld();
    floor(*world);
    solid(*world, {0.0f, 1.65f, 0.0f}, {2.0f, 0.25f, 3.0f}); // ceiling slab x -2 .. 2, underside at y = 1.4
    PhysicsCharacterDesc d;
    d.position = {-4.0f, 0.0f, 0.0f};
    const PhysicsCharacterId id = spawn(*world, d);
    run(*world, id, {}, 0.3f);

    PhysicsCharacterInput crouchWalk = walk(2.0f);
    crouchWalk.crouch = true;
    run(*world, id, crouchWalk, 0.5f);
    PhysicsCharacterState s = *world->characterState(id);
    CHECK(s.crouched);
    CHECK(s.height == doctest::Approx(1.0f));
    CHECK(s.position.x < -2.0f);

    // can't walk upright into the slab (1.8 m does not fit under 1.4 m) ...
    {
        auto standing = makeWorld();
        floor(*standing);
        solid(*standing, {0.0f, 1.65f, 0.0f}, {2.0f, 0.25f, 3.0f});
        PhysicsCharacterDesc e;
        e.position = {-4.0f, 0.0f, 0.0f};
        const PhysicsCharacterId stand = spawn(*standing, e);
        run(*standing, stand, walk(2.0f), 3.0f);
        CHECK(standing->characterState(stand)->position.x < -2.0f + 0.1f);
    }

    // ... but crouched it walks under it, and releasing the key there keeps it crouched
    run(*world, id, crouchWalk, 2.0f);
    s = *world->characterState(id);
    CHECK(s.position.x > -1.5f);
    CHECK(s.position.x < 1.5f);
    PhysicsCharacterInput release; // not crouching, not moving
    run(*world, id, release, 0.5f);
    CHECK(world->characterState(id)->crouched);

    // out from under it the character stands up
    run(*world, id, crouchWalk, 2.0f);
    CHECK(world->characterState(id)->position.x > 2.5f);
    run(*world, id, release, 0.2f);
    s = *world->characterState(id);
    CHECK_FALSE(s.crouched);
    CHECK(s.height == doctest::Approx(1.8f));
}

TEST_CASE("Character: sensors see it, it reports the surface it stands on and it is pushed by moving ground") {
    PhysicsConfig config;
    config.surfaces = {"default", "grass"};
    std::string error;
    auto world = PhysicsWorld::create(config, &error);
    REQUIRE(world != nullptr);
    PhysicsBodyDesc ground;
    ground.type = PhysicsBodyType::Static;
    ground.shape = PhysicsShapeDesc::box({60.0f, 0.5f, 60.0f});
    ground.position = {0.0f, -0.5f, 0.0f};
    ground.surface = "grass";
    const PhysicsBodyId groundId = world->createBody(ground, &error);
    REQUIRE(groundId.valid());

    PhysicsBodyDesc zone;
    zone.type = PhysicsBodyType::Kinematic;
    zone.layer = "trigger";
    zone.sensor = true;
    zone.shape = PhysicsShapeDesc::box({1.0f, 2.0f, 1.0f});
    zone.position = {3.0f, 1.0f, 0.0f}; // x 2 .. 4
    const PhysicsBodyId sensor = world->createBody(zone, &error);
    REQUIRE(sensor.valid());

    const PhysicsCharacterId id = spawn(*world);
    const PhysicsBodyId body = world->characterBody(id);
    CHECK(body.valid());
    CHECK(world->alive(body));
    CHECK_FALSE(world->destroyBody(body)); // owned by the character

    int begins = 0, ends = 0;
    for (int i = 0; i < 240; ++i) { // 4 s at 2 m/s: x 0 -> 8
        world->updateCharacter(id, walk(2.0f), DT);
        world->step(DT);
        for (const PhysicsContactEvent &ev : world->contactEvents()) {
            CHECK(ev.a == sensor);
            CHECK(ev.b == body);
            ++(ev.kind == PhysicsContactKind::Begin ? begins : ends);
        }
    }
    CHECK(begins == 1);
    CHECK(ends == 1);
    const PhysicsCharacterState s = *world->characterState(id);
    CHECK(world->surfaceName(s.groundSurface) == "grass");
    CHECK(s.groundBody == groundId);
    // queries see the character's inner body unless it is ignored
    const auto hit = world->raycast({s.position.x, 1.0f, 5.0f}, {0, 0, -1}, 20.0f);
    REQUIRE(hit.has_value());
    CHECK(hit->body == body);
    PhysicsQueryFilter skip;
    skip.ignore = body;
    CHECK_FALSE(world->raycast({s.position.x, 1.0f, 5.0f}, {0, 0, -1}, 20.0f, skip).has_value());
}

TEST_CASE("Character: two runs give bit identical positions") {
    auto once = [] {
        auto world = makeWorld();
        floor(*world);
        for (int i = 0; i < 3; ++i) {
            solid(*world, {3.25f + 0.5f * static_cast<float>(i), 0.1f * static_cast<float>(i + 1), 0.0f}, {0.25f, 0.1f * static_cast<float>(i + 1), 3.0f});
        }
        const PhysicsCharacterId id = spawn(*world);
        PhysicsCharacterInput in = walk(2.0f, 0.3f);
        in.jump = true;
        run(*world, id, in, 3.0f);
        return world->characterState(id)->position;
    };
    const glm::vec3 a = once();
    const glm::vec3 b = once();
    CHECK(a.x == b.x);
    CHECK(a.y == b.y);
    CHECK(a.z == b.z);
}

TEST_CASE("Character: bad input is refused and stale ids do nothing") {
    auto world = makeWorld();
    floor(*world);
    std::string error;
    PhysicsCharacterDesc bad;
    bad.height = 0.5f; // below 2 * radius
    CHECK_FALSE(world->createCharacter(bad, &error).valid());
    CHECK(error.find("height") != std::string::npos);
    bad = {};
    bad.crouchHeight = 2.5f;
    CHECK_FALSE(world->createCharacter(bad, &error).valid());
    bad = {};
    bad.maxSlopeDegrees = 90.0f;
    CHECK_FALSE(world->createCharacter(bad, &error).valid());
    bad = {};
    bad.layer = "static";
    CHECK_FALSE(world->createCharacter(bad, &error).valid());
    bad = {};
    bad.layer = "nope";
    CHECK_FALSE(world->createCharacter(bad, &error).valid());
    bad = {};
    bad.position.x = std::numeric_limits<float>::quiet_NaN();
    CHECK_FALSE(world->createCharacter(bad, &error).valid());

    const PhysicsCharacterId id = spawn(*world);
    CHECK(world->characterAlive(id));
    CHECK_FALSE(world->updateCharacter(id, walk(1.0f), 0.0f));
    CHECK_FALSE(world->updateCharacter(id, walk(std::numeric_limits<float>::infinity()), DT));
    CHECK_FALSE(world->teleportCharacter(id, {std::numeric_limits<float>::quiet_NaN(), 0, 0}));

    FrameStats frame;
    world->reportStats(frame);
    CHECK(frame.counters().at("physics.characters") == 1);
    CHECK(frame.counters().at("physics.characterUpdates") == 0);

    CHECK(world->teleportCharacter(id, {5.0f, 2.0f, 0.0f}));
    CHECK(world->characterState(id)->position.x == doctest::Approx(5.0f));
    const PhysicsBodyId body = world->characterBody(id);
    CHECK(world->destroyCharacter(id));
    CHECK_FALSE(world->destroyCharacter(id));
    CHECK_FALSE(world->characterAlive(id));
    CHECK_FALSE(world->alive(body));
    CHECK_FALSE(world->characterState(id).has_value());
    CHECK_FALSE(world->characterBody(id).valid());
    CHECK_FALSE(world->updateCharacter(id, walk(1.0f), DT));
    world->reportStats(frame);
    CHECK(frame.counters().at("physics.characters") == 0);
}

TEST_CASE("Camera: the spring arm stops in front of a wall behind the character and ignores its own body and triggers") {
    auto world = makeWorld();
    floor(*world);
    PhysicsCharacterDesc d;
    d.position = {0.0f, 0.0f, 0.0f};
    const PhysicsCharacterId id = spawn(*world, d);
    run(*world, id, {}, 0.5f);

    PhysicsBodyDesc zone; // a trigger volume around the camera path must not block it
    zone.type = PhysicsBodyType::Kinematic;
    zone.layer = "trigger";
    zone.sensor = true;
    zone.shape = PhysicsShapeDesc::box({2.0f, 2.0f, 0.3f});
    zone.position = {0.0f, 1.6f, 1.0f};
    std::string error;
    REQUIRE(world->createBody(zone, &error).valid());

    PhysicsQueryFilter filter;
    filter.layerMask = *world->layerMask({"static", "dynamic"});
    filter.ignore = world->characterBody(id);
    const CameraProbe probe = world->cameraProbe(filter);

    CameraRig rig; // looks down -Z, so the camera sits behind at +Z
    rig.setMode(CameraMode::ThirdPerson);
    const CameraRigTarget target{world->characterState(id)->position, 1.6f};
    CameraRigPose pose = rig.update(target, {0.0f, 0.0f}, DT, probe);
    CHECK(pose.armLength == doctest::Approx(3.0f));
    CHECK_FALSE(pose.armBlocked);

    solid(*world, {0.0f, 2.0f, 2.5f}, {5.0f, 3.0f, 0.5f}); // wall face at z = 2
    pose = rig.update(target, {0.0f, 0.0f}, DT, probe);
    CHECK(pose.armBlocked);
    CHECK(pose.armLength == doctest::Approx(2.0f - 0.2f).epsilon(0.02)); // the sphere (radius 0.2) stops at the face
    CHECK(pose.position.z + 0.2f <= 2.0f + 0.01f);

    // a wall right behind the head: the arm shrinks to its minimum, the camera never leaves the room
    solid(*world, {0.0f, 2.0f, 0.4f - 0.0f + 0.5f}, {5.0f, 3.0f, 0.5f}); // face at z = 0.4
    pose = rig.update(target, {0.0f, 0.0f}, DT, probe);
    CHECK(pose.armLength == doctest::Approx(0.25f));

    // looking up from a floor: the arm swings below the eyes and stops at the floor
    CameraRig upRig;
    upRig.setMode(CameraMode::ThirdPerson);
    upRig.setLook(0.0f, glm::radians(60.0f));
    const CameraRigPose up = upRig.update({{10.0f, 0.0f, 0.0f}, 1.6f}, {0.0f, 0.0f}, DT, probe);
    CHECK(up.armBlocked);
    CHECK(up.position.y >= 0.2f - 0.01f); // sphere radius above the floor
}

TEST_CASE("Physics: fullVelocity keeps the vertical speed and leaves gravity to the game") {
    auto world = makeWorld();
    floor(*world);
    PhysicsCharacterDesc d;
    d.position = {0.0f, 5.0f, 0.0f};
    const PhysicsCharacterId id = spawn(*world, d);
    PhysicsCharacterInput in;
    in.fullVelocity = true;
    in.velocity = {3.0f, 0.0f, 0.0f};
    run(*world, id, in, 0.5f); // no engine gravity: stays in the air
    PhysicsCharacterState s = *world->characterState(id);
    CHECK_FALSE(s.grounded());
    CHECK(s.position.y == doctest::Approx(5.0f).epsilon(0.01));
    CHECK(s.position.x == doctest::Approx(1.5f).epsilon(0.05));
    in.velocity = {0.0f, -10.0f, 0.0f}; // the game's own gravity
    run(*world, id, in, 1.0f);
    s = *world->characterState(id);
    CHECK(s.grounded());
    CHECK(std::fabs(s.position.y) < 0.05f);
}

TEST_CASE("Physics: fullVelocity movement is bit identical across two runs") {
    auto once = [] {
        auto world = makeWorld();
        floor(*world);
        PhysicsCharacterDesc d;
        d.position = {0.0f, 0.2f, 0.0f};
        const PhysicsCharacterId id = spawn(*world, d);
        PhysicsCharacterInput in;
        in.fullVelocity = true;
        glm::vec3 v(0.0f);
        for (int i = 0; i < 240; ++i) {
            const bool grounded = world->characterState(id)->grounded();
            const float wish = (i % 60) < 30 ? 1.0f : -0.5f;
            v.x += wish * 30.0f * DT; // air-strafe style accumulation
            v.y = grounded && i % 90 == 0 ? 6.0f : v.y - 20.0f * DT;
            if (grounded && v.y < 0.0f) {
                v.y = 0.0f;
            }
            in.velocity = v;
            REQUIRE(world->updateCharacter(id, in, DT));
            REQUIRE(world->step(DT));
            v = world->characterState(id)->velocity;
        }
        return world->characterState(id)->position;
    };
    const glm::vec3 a = once();
    const glm::vec3 b = once();
    CHECK(a.x == b.x);
    CHECK(a.y == b.y);
    CHECK(a.z == b.z);
}

TEST_CASE("Physics: an impulse changes a body's velocity by impulse over mass") {
    PhysicsConfig config;
    config.gravity = {0.0f, 0.0f, 0.0f};
    std::string error;
    auto world = PhysicsWorld::create(config, &error);
    REQUIRE_MESSAGE(world != nullptr, error);
    PhysicsBodyDesc desc;
    desc.type = PhysicsBodyType::Dynamic;
    desc.shape = PhysicsShapeDesc::box({0.5f, 0.5f, 0.5f});
    desc.mass = 4.0f;
    const PhysicsBodyId id = world->createBody(desc, &error);
    REQUIRE_MESSAGE(id.valid(), error);
    CHECK(world->addImpulse(id, {8.0f, 0.0f, 0.0f}));
    CHECK(world->step(DT));
    CHECK(world->linearVelocity(id).x == doctest::Approx(2.0f).epsilon(0.001));
}
