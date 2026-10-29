// Ragdolls (Task 13.4, decision 133): the builder from a skeleton and the physics-side ragdoll. No GPU, no window.
#include "stok/core/frame_stats.hpp"
#include "stok/physics/physics_world.hpp"
#include "stok/runtime/ragdoll_builder.hpp"

#include <doctest/doctest.h>

#include <cmath>
#include <cstring>
#include <string>
#include <vector>

namespace {

using namespace stok;

constexpr float DT = 1.0f / 60.0f;

JointTransform at(float x, float y, float z) {
    JointTransform t;
    t.translation = {x, y, z};
    return t;
}

// pelvis(0) -> spine(1) -> head(2) -> head_end(3, leaf); pelvis -> thigh_L(4) -> calf_L(5) -> foot_L(6) -> toe_L(7, leaf)
Skeleton makeSkeleton() {
    std::string error;
    auto skeleton = Skeleton::create({"pelvis", "spine", "head", "head_end", "thigh_L", "calf_L", "foot_L", "toe_L"}, {-1, 0, 1, 2, 0, 4, 5, 6},
                                     {at(0, 1, 0), at(0, 0.2f, 0), at(0, 0.3f, 0), at(0, 0.15f, 0), at(0.1f, -0.05f, 0), at(0, -0.4f, 0), at(0, -0.4f, 0), at(0, 0, 0.1f)},
                                     &error);
    REQUIRE_MESSAGE(skeleton.has_value(), error);
    return std::move(*skeleton);
}

RagdollBuild buildFor(const Skeleton &skeleton, const RagdollOverrides &overrides = {}) {
    std::vector<JointTransform> bind(skeleton.jointCount());
    std::vector<glm::mat4> model(skeleton.jointCount());
    // the bind pose is what Skeleton::create stored: rebuild the local transforms through the public pose of the test skeleton
    const JointTransform locals[] = {at(0, 1, 0), at(0, 0.2f, 0), at(0, 0.3f, 0), at(0, 0.15f, 0), at(0.1f, -0.05f, 0), at(0, -0.4f, 0), at(0, -0.4f, 0), at(0, 0, 0.1f)};
    for (size_t j = 0; j < bind.size(); ++j) {
        bind[j] = locals[j];
    }
    REQUIRE(skeleton.localToModel(bind, model));
    RagdollBuild build;
    std::string error;
    REQUIRE_MESSAGE(buildRagdoll(skeleton, model, glm::mat4(1.0f), overrides, &build, &error), error);
    return build;
}

std::unique_ptr<PhysicsWorld> makeWorldWithFloor() {
    std::string error;
    auto world = PhysicsWorld::create({}, &error);
    REQUIRE_MESSAGE(world != nullptr, error);
    PhysicsBodyDesc floor;
    floor.type = PhysicsBodyType::Static;
    floor.shape = PhysicsShapeDesc::box({50.0f, 0.5f, 50.0f});
    floor.position = {0.0f, -0.5f, 0.0f};
    REQUIRE_MESSAGE(world->createBody(floor, &error).valid(), error);
    return world;
}

std::vector<glm::vec3> dropAndRest(const RagdollBuild &build, float seconds) {
    auto world = makeWorldWithFloor();
    std::string error;
    const PhysicsRagdollId id = world->createRagdoll(build.desc, &error);
    REQUIRE_MESSAGE(id.valid(), error);
    for (int i = 0; i < static_cast<int>(seconds / DT); ++i) {
        REQUIRE(world->step(DT));
    }
    std::vector<glm::vec3> positions;
    for (const PhysicsBodyId body : world->ragdollBodies(id)) {
        positions.push_back(world->position(body));
    }
    return positions;
}

} // namespace

TEST_CASE("Ragdoll: one body per joint that has a bone") {
    const Skeleton skeleton = makeSkeleton();
    const RagdollBuild build = buildFor(skeleton);
    // the leaves head_end and toe_L get none: 8 joints - 2 leaves
    CHECK(build.desc.bodies.size() == 6);
    CHECK(build.jointOfBody.size() == 6);
    CHECK(build.restOffset.size() == 6);
    CHECK(build.jointInBody.size() == 6);
    CHECK(build.desc.bodies.front().parent == -1);
    for (size_t b = 1; b < build.desc.bodies.size(); ++b) {
        CHECK(build.desc.bodies[b].parent >= 0);
        CHECK(build.desc.bodies[b].parent < static_cast<int32_t>(b));
    }
}

TEST_CASE("Ragdoll: generated limits and sizes are valid") {
    const Skeleton skeleton = makeSkeleton();
    const RagdollBuild build = buildFor(skeleton);
    for (const PhysicsRagdollBody &body : build.desc.bodies) {
        CHECK(body.swingDegrees > 0.0f);
        CHECK(body.swingDegrees <= 180.0f);
        CHECK(body.twistMinDegrees >= -180.0f);
        CHECK(body.twistMinDegrees <= body.twistMaxDegrees);
        CHECK(body.twistMaxDegrees <= 180.0f);
        CHECK(body.radius >= 0.03f - 1e-6f);
        CHECK(body.radius <= 0.12f);
        CHECK(body.halfHeight >= 0.0f);
    }
    // the calf is a knee-like joint: a tighter twist than the spine
    for (size_t b = 0; b < build.jointOfBody.size(); ++b) {
        if (skeleton.name(build.jointOfBody[b]) == "calf_L") {
            CHECK(build.desc.bodies[b].swingDegrees == doctest::Approx(70.0f));
            CHECK(build.desc.bodies[b].twistMaxDegrees == doctest::Approx(5.0f));
        }
    }
}

TEST_CASE("Ragdoll: overrides change radius and limits and can exclude a joint") {
    const Skeleton skeleton = makeSkeleton();
    RagdollOverrides overrides;
    std::string error;
    REQUIRE_MESSAGE(parseRagdollOverrides(R"({"friction": 0.9, "joints": {"calf_L": {"radius": 0.05, "swing": 100}, "foot_L": {"exclude": true}}})", &overrides, &error), error);
    const RagdollBuild build = buildFor(skeleton, overrides);
    CHECK(build.desc.bodies.size() == 5);
    CHECK(build.desc.friction == doctest::Approx(0.9f));
    for (size_t b = 0; b < build.jointOfBody.size(); ++b) {
        CHECK(skeleton.name(build.jointOfBody[b]) != "foot_L");
        if (skeleton.name(build.jointOfBody[b]) == "calf_L") {
            CHECK(build.desc.bodies[b].swingDegrees == doctest::Approx(100.0f));
            CHECK(build.desc.bodies[b].radius == doctest::Approx(0.05f));
        }
    }
}

TEST_CASE("Ragdoll: bad override files are refused with a message") {
    RagdollOverrides overrides;
    std::string error;
    CHECK_FALSE(parseRagdollOverrides("{ not json", &overrides, &error));
    CHECK_FALSE(error.empty());
    error.clear();
    CHECK_FALSE(parseRagdollOverrides(R"({"joints": {"spine": {"swing": 270}}})", &overrides, &error));
    CHECK_FALSE(error.empty());
}

TEST_CASE("Ragdoll: a dropped ragdoll rests above the floor within 5 s") {
    const Skeleton skeleton = makeSkeleton();
    const RagdollBuild build = buildFor(skeleton);
    const std::vector<glm::vec3> rest = dropAndRest(build, 5.0f);
    REQUIRE(rest.size() == build.desc.bodies.size());
    for (size_t b = 0; b < rest.size(); ++b) {
        CHECK(std::isfinite(rest[b].x));
        CHECK(rest[b].y > 0.0f);
        // a limb capsule never sinks into the floor: its centre stays at least its radius above y = 0
        CHECK(rest[b].y >= build.desc.bodies[b].radius - 0.02f);
        CHECK(rest[b].y < 1.2f);
    }
}

TEST_CASE("Ragdoll: the same fixed dt gives the same resting pose") {
    const Skeleton skeleton = makeSkeleton();
    const RagdollBuild build = buildFor(skeleton);
    const std::vector<glm::vec3> a = dropAndRest(build, 3.0f);
    const std::vector<glm::vec3> b = dropAndRest(build, 3.0f);
    REQUIRE(a.size() == b.size());
    CHECK(std::memcmp(a.data(), b.data(), a.size() * sizeof(glm::vec3)) == 0);
}

TEST_CASE("Ragdoll: create and destroy keep the stats and the bodies in step") {
    const Skeleton skeleton = makeSkeleton();
    const RagdollBuild build = buildFor(skeleton);
    auto world = makeWorldWithFloor();
    std::string error;
    const PhysicsRagdollId id = world->createRagdoll(build.desc, &error);
    REQUIRE_MESSAGE(id.valid(), error);
    CHECK(world->ragdollAlive(id));
    CHECK(world->ragdollBodies(id).size() == 6);
    FrameStats frame;
    world->reportStats(frame);
    CHECK(frame.counters().at("physics.ragdolls") == 1);
    CHECK(frame.counters().at("physics.ragdoll_bodies") == 6);
    // ragdoll bodies are owned by the ragdoll: destroyBody refuses them
    CHECK_FALSE(world->destroyBody(world->ragdollBodies(id).front()));
    CHECK(world->destroyRagdoll(id));
    CHECK_FALSE(world->ragdollAlive(id));
    CHECK(world->ragdollBodies(id).empty());
    CHECK_FALSE(world->destroyRagdoll(id));
    world->reportStats(frame);
    CHECK(frame.counters().at("physics.ragdolls") == 0);
    CHECK(frame.counters().at("physics.ragdoll_bodies") == 0);
}

TEST_CASE("Ragdoll: createRagdoll refuses a bad description") {
    auto world = makeWorldWithFloor();
    std::string error;
    PhysicsRagdollDesc empty;
    CHECK_FALSE(world->createRagdoll(empty, &error).valid());
    CHECK_FALSE(error.empty());

    const Skeleton skeleton = makeSkeleton();
    PhysicsRagdollDesc bad = buildFor(skeleton).desc;
    bad.bodies[2].parent = 5; // a parent after the child
    error.clear();
    CHECK_FALSE(world->createRagdoll(bad, &error).valid());
    CHECK_FALSE(error.empty());

    bad = buildFor(skeleton).desc;
    bad.bodies[1].swingDegrees = 400.0f;
    error.clear();
    CHECK_FALSE(world->createRagdoll(bad, &error).valid());
    CHECK_FALSE(error.empty());
}

TEST_CASE("Ragdoll: an impulse moves the bodies and a drive call is accepted") {
    const Skeleton skeleton = makeSkeleton();
    const RagdollBuild build = buildFor(skeleton);
    auto world = makeWorldWithFloor();
    std::string error;
    const PhysicsRagdollId id = world->createRagdoll(build.desc, &error);
    REQUIRE_MESSAGE(id.valid(), error);
    const std::vector<PhysicsBodyId> bodies = world->ragdollBodies(id);
    CHECK(world->addRagdollImpulse(id, {40.0f, 0.0f, 0.0f}));
    std::vector<glm::quat> targets;
    for (const PhysicsRagdollBody &body : build.desc.bodies) {
        targets.push_back(body.rotation);
    }
    CHECK(world->driveRagdoll(id, 0.5f, targets));
    for (int i = 0; i < 30; ++i) {
        REQUIRE(world->step(DT));
    }
    CHECK(world->position(bodies.front()).x > 0.05f);
}
