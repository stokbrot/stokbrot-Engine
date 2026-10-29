// Inverse kinematics (Task 13.3c): two-bone reach, pole, look-at and foot IK on a pose. No GPU, no window.
#include "stok/anim/ik.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <vector>

namespace {

using namespace stok;

Skeleton make(std::vector<std::string> names, std::vector<int32_t> parents, std::vector<glm::vec3> offsets) {
    std::vector<JointTransform> bind(names.size());
    for (size_t i = 0; i < offsets.size(); ++i) {
        bind[i].translation = offsets[i];
    }
    std::string error;
    auto skeleton = Skeleton::create(std::move(names), std::move(parents), bind, &error);
    REQUIRE_MESSAGE(skeleton.has_value(), error);
    return std::move(*skeleton);
}

std::vector<glm::mat4> modelOf(const Skeleton &skeleton, const std::vector<JointTransform> &pose) {
    std::vector<glm::mat4> model(skeleton.jointCount());
    REQUIRE(skeleton.localToModel(pose, model));
    return model;
}

glm::vec3 positionOf(const std::vector<glm::mat4> &model, size_t joint) { return glm::vec3(model[joint][3]); }

// An arm lying along +X: shoulder at the origin, elbow at 1, wrist at 2.
Skeleton arm() { return make({"shoulder", "elbow", "wrist"}, {-1, 0, 1}, {{0, 0, 0}, {1, 0, 0}, {1, 0, 0}}); }

} // namespace

TEST_CASE("IK: a reachable target is reached within a millimetre") {
    const Skeleton skeleton = arm();
    std::vector<JointTransform> pose(skeleton.bindPose().begin(), skeleton.bindPose().end());
    bool reached = false;
    const glm::vec3 target(1.0f, 1.0f, 0.0f);
    REQUIRE(applyTwoBone(skeleton, pose, 0, 1, 2, target, glm::vec3(0, 5, 0), 1.0f, &reached));
    CHECK(reached);
    const auto model = modelOf(skeleton, pose);
    CHECK(glm::length(positionOf(model, 2) - target) < 0.001f);
    CHECK(glm::length(positionOf(model, 1)) == doctest::Approx(1.0f).epsilon(1e-3)); // the bones keep their length
}

TEST_CASE("IK: an unreachable target stretches the limb towards it") {
    const Skeleton skeleton = arm();
    std::vector<JointTransform> pose(skeleton.bindPose().begin(), skeleton.bindPose().end());
    bool reached = true;
    REQUIRE(applyTwoBone(skeleton, pose, 0, 1, 2, glm::vec3(0, 5, 0), glm::vec3(0, 0, 5), 1.0f, &reached));
    CHECK_FALSE(reached);
    const auto model = modelOf(skeleton, pose);
    CHECK(glm::length(positionOf(model, 2) - glm::vec3(0, 2, 0)) < 0.001f);
    CHECK(glm::length(positionOf(model, 1) - glm::vec3(0, 1, 0)) < 0.01f); // a hair short of full extension keeps the knee defined
}

TEST_CASE("IK: the pole decides which way the elbow bends") {
    const Skeleton skeleton = arm();
    for (const float side : {1.0f, -1.0f}) {
        std::vector<JointTransform> pose(skeleton.bindPose().begin(), skeleton.bindPose().end());
        REQUIRE(applyTwoBone(skeleton, pose, 0, 1, 2, glm::vec3(1.2f, 0, 0), glm::vec3(0, 3 * side, 0), 1.0f));
        const auto model = modelOf(skeleton, pose);
        CHECK(glm::length(positionOf(model, 2) - glm::vec3(1.2f, 0, 0)) < 0.001f);
        CHECK(positionOf(model, 1).y * side > 0.1f);
    }
    std::vector<JointTransform> pose(skeleton.bindPose().begin(), skeleton.bindPose().end());
    REQUIRE(applyTwoBone(skeleton, pose, 0, 1, 2, glm::vec3(1.2f, 0, 0), glm::vec3(0, 0, -3), 1.0f));
    CHECK(positionOf(modelOf(skeleton, pose), 1).z < -0.1f);
}

TEST_CASE("IK: weight 0 leaves the pose alone and weight 0.5 is half way") {
    const Skeleton skeleton = arm();
    std::vector<JointTransform> pose(skeleton.bindPose().begin(), skeleton.bindPose().end());
    REQUIRE(applyTwoBone(skeleton, pose, 0, 1, 2, glm::vec3(0, 1, 0), glm::vec3(0, 0, 3), 0.0f));
    CHECK(glm::length(positionOf(modelOf(skeleton, pose), 2) - glm::vec3(2, 0, 0)) < 0.001f);
    REQUIRE(applyTwoBone(skeleton, pose, 0, 1, 2, glm::vec3(0, 1, 0), glm::vec3(0, 0, 3), 0.5f));
    CHECK(glm::length(positionOf(modelOf(skeleton, pose), 2) - glm::vec3(1, 0.5f, 0)) < 0.001f);
}

TEST_CASE("IK: a chain that is not root mid end is refused") {
    const Skeleton skeleton = arm();
    std::vector<JointTransform> pose(skeleton.bindPose().begin(), skeleton.bindPose().end());
    CHECK_FALSE(applyTwoBone(skeleton, pose, 0, 2, 1, glm::vec3(1, 1, 0), glm::vec3(0, 1, 0), 1.0f));
}

TEST_CASE("IK: a look-at chain turns the head to the target") {
    const Skeleton skeleton = make({"spine", "neck", "head"}, {-1, 0, 1}, {{0, 0, 0}, {0, 1, 0}, {0, 1, 0}});
    const glm::vec3 target(6, 4, 3);
    for (const float weight : {1.0f, 0.0f}) {
        std::vector<JointTransform> pose(skeleton.bindPose().begin(), skeleton.bindPose().end());
        const size_t chain[] = {1, 2};
        REQUIRE(applyLookAt(skeleton, pose, chain, glm::vec3(0, 0, 1), target, weight));
        const auto model = modelOf(skeleton, pose);
        const glm::vec3 forward = glm::mat3(model[2]) * glm::vec3(0, 0, 1);
        const glm::vec3 want = glm::normalize(target - positionOf(model, 2));
        if (weight == 1.0f) {
            CHECK(glm::dot(glm::normalize(forward), want) > 0.9999f);
        } else {
            CHECK(glm::dot(glm::normalize(forward), glm::vec3(0, 0, 1)) > 0.9999f);
        }
    }
}

TEST_CASE("IK: a look-at turn is limited per joint") {
    const Skeleton skeleton = make({"spine", "head"}, {-1, 0}, {{0, 0, 0}, {0, 1, 0}});
    std::vector<JointTransform> pose(skeleton.bindPose().begin(), skeleton.bindPose().end());
    const size_t chain[] = {1};
    REQUIRE(applyLookAt(skeleton, pose, chain, glm::vec3(0, 0, 1), glm::vec3(-10, 1, 0), 1.0f, 0.5f));
    const glm::vec3 forward = glm::mat3(modelOf(skeleton, pose)[1]) * glm::vec3(0, 0, 1);
    CHECK(std::acos(std::clamp(glm::dot(forward, glm::vec3(0, 0, 1)), -1.0f, 1.0f)) == doctest::Approx(0.5f).epsilon(0.01));
}

namespace {

// root, pelvis at 1 m, two legs of 1 m (hip, knee a little forward, ankle on the floor of the origin).
Skeleton biped() {
    return make({"root", "pelvis", "hipL", "kneeL", "ankleL", "hipR", "kneeR", "ankleR"}, {-1, 0, 1, 2, 3, 1, 5, 6},
                {{0, 0, 0}, {0, 1, 0}, {-0.2f, 0, 0}, {0, -0.5f, 0.05f}, {0, -0.5f, -0.05f}, {0.2f, 0, 0}, {0, -0.5f, 0.05f}, {0, -0.5f, -0.05f}});
}

FootIKConfig bipedConfig() {
    FootIKConfig config;
    config.pelvis = 1;
    config.legs[0][0] = 2;
    config.legs[0][1] = 3;
    config.legs[0][2] = 4;
    config.legs[1][0] = 5;
    config.legs[1][1] = 6;
    config.legs[1][2] = 7;
    return config;
}

} // namespace

TEST_CASE("IK: feet follow a step and the pelvis goes down to the lower one") {
    const Skeleton skeleton = biped();
    const FootIKConfig config = bipedConfig();
    // left foot on a floor 0.2 m below the origin, right foot on the origin's floor
    const GroundProbe probe = [](const glm::vec3 &origin, float, glm::vec3 &position, glm::vec3 &normal) {
        position = glm::vec3(origin.x, origin.x < 0.0f ? -0.2f : 0.0f, origin.z);
        normal = glm::vec3(0, 1, 0);
        return true;
    };
    std::vector<JointTransform> pose(skeleton.bindPose().begin(), skeleton.bindPose().end());
    FootIKState state;
    int solves = 0;
    for (int i = 0; i < 4; ++i) {
        pose.assign(skeleton.bindPose().begin(), skeleton.bindPose().end());
        solves += applyFootIK(skeleton, pose, config, state, glm::mat4(1.0f), probe, 10.0f); // a long step: no smoothing left
    }
    CHECK(solves == 8);
    const auto model = modelOf(skeleton, pose);
    CHECK(positionOf(model, 4).y == doctest::Approx(-0.2f).epsilon(0.005)); // left ankle on its floor
    CHECK(std::abs(positionOf(model, 7).y) < 0.001f);                       // right ankle on its floor
    CHECK(positionOf(model, 1).y == doctest::Approx(0.8f).epsilon(0.001));  // pelvis down by 0.2
}

TEST_CASE("IK: foot IK without a ground leaves the pose and the offsets are smoothed") {
    const Skeleton skeleton = biped();
    const FootIKConfig config = bipedConfig();
    std::vector<JointTransform> pose(skeleton.bindPose().begin(), skeleton.bindPose().end());
    FootIKState state;
    const GroundProbe none = [](const glm::vec3 &, float, glm::vec3 &, glm::vec3 &) { return false; };
    applyFootIK(skeleton, pose, config, state, glm::mat4(1.0f), none, 0.016f);
    CHECK(state.pelvis == 0.0f);
    const GroundProbe low = [](const glm::vec3 &origin, float, glm::vec3 &position, glm::vec3 &normal) {
        position = glm::vec3(origin.x, -0.3f, origin.z);
        normal = glm::vec3(0, 1, 0);
        return true;
    };
    applyFootIK(skeleton, pose, config, state, glm::mat4(1.0f), low, 0.016f);
    CHECK(state.pelvis < 0.0f);
    CHECK(state.pelvis > -0.3f); // on its way, not there in one frame
}

TEST_CASE("IK: a slope turns the ankle to the ground normal") {
    const Skeleton skeleton = biped();
    FootIKConfig config = bipedConfig();
    std::vector<JointTransform> pose(skeleton.bindPose().begin(), skeleton.bindPose().end());
    FootIKState state;
    const glm::vec3 slope = glm::normalize(glm::vec3(0, 1, 0.5f));
    const GroundProbe probe = [&](const glm::vec3 &origin, float, glm::vec3 &position, glm::vec3 &normal) {
        position = glm::vec3(origin.x, 0.0f, origin.z);
        normal = slope;
        return true;
    };
    applyFootIK(skeleton, pose, config, state, glm::mat4(1.0f), probe, 1.0f);
    const auto model = modelOf(skeleton, pose);
    const glm::vec3 up = glm::mat3(model[4]) * glm::vec3(0, 1, 0);
    CHECK(glm::dot(glm::normalize(up), slope) > 0.999f);
}
