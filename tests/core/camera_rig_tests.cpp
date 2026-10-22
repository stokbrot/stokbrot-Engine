// The camera rig (Task 7.7): first person, third person with a spring arm, switching. Pure maths, no GPU, no physics.
#include "stok/core/camera_rig.hpp"
#include "stok/core/frame_stats.hpp"

#include <doctest/doctest.h>

#include <glm/gtc/constants.hpp>

#include <cmath>
#include <limits>

namespace {

using namespace stok;

constexpr float DT = 1.0f / 60.0f;
const CameraRigTarget STANDING{{2.0f, 0.0f, 3.0f}, 1.6f};

void checkVec(const glm::vec3 &a, const glm::vec3 &b, float eps = 1e-4f) {
    CHECK(a.x == doctest::Approx(b.x).epsilon(eps));
    CHECK(a.y == doctest::Approx(b.y).epsilon(eps));
    CHECK(a.z == doctest::Approx(b.z).epsilon(eps));
}

// a wall `distance` metres from the pivot, on the way of the arm, whatever the direction
CameraProbe wallAt(float distance) {
    return [distance](const glm::vec3 &, const glm::vec3 &, float maxDistance, float) -> std::optional<float> {
        return distance < maxDistance ? std::optional<float>(distance) : std::nullopt;
    };
}

} // namespace

TEST_CASE("CameraRig: first person sits at the eyes and looks where yaw and pitch say") {
    CameraRig rig;
    CameraRigPose pose = rig.update(STANDING, {0.0f, 0.0f}, DT);
    checkVec(pose.position, {2.0f, 1.6f, 3.0f});
    checkVec(pose.forward, {0.0f, 0.0f, -1.0f});
    CHECK(pose.mode == CameraMode::FirstPerson);
    CHECK(pose.armLength == 0.0f);

    pose = rig.update(STANDING, {glm::half_pi<float>(), 0.0f}, DT); // positive yaw turns left: -Z becomes -X
    checkVec(pose.forward, {-1.0f, 0.0f, 0.0f});
    pose = rig.update(STANDING, {-glm::half_pi<float>(), glm::quarter_pi<float>()}, DT); // back to -Z, 45 degrees up
    checkVec(pose.forward, {0.0f, std::sqrt(0.5f), -std::sqrt(0.5f)});
    checkVec(pose.orientation * glm::vec3(0, 0, -1), pose.forward);
    checkVec(pose.orientation * glm::vec3(0, 1, 0), {0.0f, std::sqrt(0.5f), std::sqrt(0.5f)}); // up tilts back with the pitch
}

TEST_CASE("CameraRig: pitch is clamped and yaw wraps") {
    CameraRig rig;
    rig.update(STANDING, {0.0f, 10.0f}, DT);
    CHECK(rig.pitch() == doctest::Approx(glm::radians(85.0f)));
    rig.update(STANDING, {0.0f, -20.0f}, DT);
    CHECK(rig.pitch() == doctest::Approx(glm::radians(-85.0f)));
    rig.setLook(3.0f * glm::pi<float>(), 0.0f);
    CHECK(std::fabs(std::fabs(rig.yaw()) - glm::pi<float>()) < 1e-4f);
    rig.setLook(0.5f, 0.25f);
    rig.setLook(std::numeric_limits<float>::quiet_NaN(), 1.0f); // ignored as a whole
    CHECK(rig.yaw() == doctest::Approx(0.5f));
    CHECK(rig.pitch() == doctest::Approx(0.25f));
}

TEST_CASE("CameraRig: third person puts the camera one arm length behind the eyes") {
    CameraRig rig;
    rig.setMode(CameraMode::ThirdPerson);
    CameraRigPose pose = rig.update(STANDING, {0.0f, 0.0f}, DT);
    checkVec(pose.pivot, {2.0f, 1.6f, 3.0f});
    checkVec(pose.position, {2.0f, 1.6f, 6.0f}); // behind = +Z when looking down -Z
    CHECK(pose.armLength == doctest::Approx(3.0f));
    CHECK_FALSE(pose.armBlocked);

    rig.setLook(glm::half_pi<float>(), glm::radians(30.0f)); // looking left and 30 degrees up: the camera is right of and below the eyes
    pose = rig.update(STANDING, {0.0f, 0.0f}, DT);
    checkVec(pose.position, pose.pivot - pose.forward * 3.0f);
    CHECK(pose.position.x > pose.pivot.x);
    CHECK(pose.position.y < pose.pivot.y);
    CHECK(glm::length(pose.position - pose.pivot) == doctest::Approx(3.0f));

    CameraRigConfig shoulder;
    shoulder.shoulderOffset = 0.5f;
    CameraRig over(shoulder);
    over.setMode(CameraMode::ThirdPerson);
    pose = over.update(STANDING, {0.0f, 0.0f}, DT);
    checkVec(pose.pivot, {2.5f, 1.6f, 3.0f}); // looking down -Z, right is +X
}

TEST_CASE("CameraRig: the spring arm is cut short at once and grows back at the zoom speed") {
    CameraRig rig;
    rig.setMode(CameraMode::ThirdPerson);
    CameraRigPose pose = rig.update(STANDING, {0.0f, 0.0f}, DT, wallAt(1.2f));
    CHECK(pose.armLength == doctest::Approx(1.2f));
    CHECK(pose.armBlocked);
    checkVec(pose.position, {2.0f, 1.6f, 4.2f});

    pose = rig.update(STANDING, {0.0f, 0.0f}, DT, wallAt(0.05f)); // inside the wall: never closer than minArmLength
    CHECK(pose.armLength == doctest::Approx(0.25f));

    pose = rig.update(STANDING, {0.0f, 0.0f}, 0.1f, {}); // free again: +6 m/s * 0.1 s
    CHECK(pose.armLength == doctest::Approx(0.85f));
    for (int i = 0; i < 60; ++i) {
        pose = rig.update(STANDING, {0.0f, 0.0f}, DT, {});
    }
    CHECK(pose.armLength == doctest::Approx(3.0f));
    CHECK_FALSE(pose.armBlocked);

    pose = rig.update(STANDING, {0.0f, 0.0f}, DT, wallAt(2.0f)); // shortens straight away again
    CHECK(pose.armLength == doctest::Approx(2.0f));
}

TEST_CASE("CameraRig: the probe gets the pivot, the backwards direction, the arm length and the radius") {
    CameraRig rig;
    rig.setLook(glm::half_pi<float>(), 0.0f); // forward -X, behind +X
    rig.setMode(CameraMode::ThirdPerson);
    int calls = 0;
    rig.update(STANDING, {0.0f, 0.0f}, DT, [&](const glm::vec3 &origin, const glm::vec3 &direction, float maxDistance, float radius) -> std::optional<float> {
        ++calls;
        checkVec(origin, {2.0f, 1.6f, 3.0f});
        checkVec(direction, {1.0f, 0.0f, 0.0f});
        CHECK(maxDistance == doctest::Approx(3.0f));
        CHECK(radius == doctest::Approx(0.2f));
        return std::nullopt;
    });
    CHECK(calls == 1);
    rig.setMode(CameraMode::FirstPerson);
    rig.update(STANDING, {0.0f, 0.0f}, DT, [&](const glm::vec3 &, const glm::vec3 &, float, float) -> std::optional<float> {
        ++calls;
        return std::nullopt;
    });
    CHECK(calls == 1); // first person never probes
}

TEST_CASE("CameraRig: switching keeps look and followed position and flips the visibility flags") {
    CameraRig rig;
    rig.setLook(0.7f, -0.3f);
    const CameraRigPose first = rig.update(STANDING, {0.0f, 0.0f}, DT);
    CHECK(first.bodyHiddenFromOwner);
    CHECK(first.armsVisible);

    CHECK(rig.toggleMode());
    CHECK(rig.pose().mode == CameraMode::ThirdPerson); // the flags flip with the switch, not only at the next update
    CHECK_FALSE(rig.pose().bodyHiddenFromOwner);
    CHECK_FALSE(rig.pose().armsVisible);
    const CameraRigPose third = rig.update(STANDING, {0.0f, 0.0f}, DT);
    CHECK_FALSE(third.bodyHiddenFromOwner);
    CHECK_FALSE(third.armsVisible);
    CHECK(third.yaw == first.yaw);
    CHECK(third.pitch == first.pitch);
    checkVec(third.forward, first.forward);
    checkVec(third.pivot, first.position); // third person orbits the point where the eyes were
    checkVec(third.position, first.position - first.forward * 3.0f);

    CHECK(rig.toggleMode());
    const CameraRigPose again = rig.update(STANDING, {0.0f, 0.0f}, DT);
    CHECK(again.position == first.position); // exactly the same eye again
    CHECK(again.bodyHiddenFromOwner);
    CHECK(again.armsVisible);
    CHECK_FALSE(rig.setMode(CameraMode::FirstPerson)); // already there
    CHECK(rig.stats().modeSwitches == 2);
}

TEST_CASE("CameraRig: a switch to third person takes the probed arm at once instead of growing out of the head") {
    CameraRig rig;
    rig.setMode(CameraMode::ThirdPerson);
    rig.update(STANDING, {0.0f, 0.0f}, DT, wallAt(1.0f));
    rig.setMode(CameraMode::FirstPerson);
    rig.update(STANDING, {0.0f, 0.0f}, DT);
    rig.setMode(CameraMode::ThirdPerson);
    CHECK(rig.update(STANDING, {0.0f, 0.0f}, DT).armLength == doctest::Approx(3.0f));
    rig.setMode(CameraMode::FirstPerson);
    rig.setMode(CameraMode::ThirdPerson);
    CHECK(rig.update(STANDING, {0.0f, 0.0f}, DT, wallAt(1.5f)).armLength == doctest::Approx(1.5f));
}

TEST_CASE("CameraRig: crouching lowers the eyes and bad input changes nothing") {
    CameraRig rig;
    const CameraRigPose standing = rig.update(STANDING, {0.0f, 0.0f}, DT);
    const CameraRigPose crouched = rig.update({STANDING.feet, 0.9f}, {0.0f, 0.0f}, DT);
    CHECK(crouched.position.y == doctest::Approx(0.9f));
    CHECK(standing.position.y == doctest::Approx(1.6f));

    const float nan = std::numeric_limits<float>::quiet_NaN();
    const glm::vec3 before = rig.pose().position;
    rig.update({{nan, 0.0f, 0.0f}, 1.6f}, {0.0f, 0.0f}, DT);
    rig.update(STANDING, {nan, 0.0f}, DT);
    rig.update(STANDING, {0.0f, 0.0f}, 0.0f);
    rig.update(STANDING, {0.0f, 0.0f}, 2.0f);
    CHECK(rig.pose().position == before);
    CHECK(rig.stats().updates == 2);

    CameraRigConfig bad;
    bad.armLength = 0.0f;
    CHECK_FALSE(rig.setConfig(bad));
    bad = {};
    bad.minArmLength = 5.0f;
    CHECK_FALSE(rig.setConfig(bad));
    bad = {};
    bad.probeRadius = nan;
    CHECK_FALSE(rig.setConfig(bad));
    bad = {};
    bad.minPitch = 1.0f;
    bad.maxPitch = 0.0f;
    CHECK_FALSE(rig.setConfig(bad));
    CHECK(rig.config().armLength == 3.0f);
    CameraRigConfig tight;
    tight.maxPitch = 0.5f;
    rig.setLook(0.0f, 1.2f);
    CHECK(rig.setConfig(tight));
    CHECK(rig.pitch() == doctest::Approx(0.5f));

    CameraRig fallback(bad);
    CHECK(fallback.config().armLength == 3.0f);
}

TEST_CASE("CameraRig: stats are reported") {
    CameraRig rig;
    rig.setMode(CameraMode::ThirdPerson);
    rig.update(STANDING, {0.0f, 0.0f}, DT, wallAt(1.0f));
    rig.update(STANDING, {0.0f, 0.0f}, DT, wallAt(5.0f));
    FrameStats frame;
    rig.reportStats(frame);
    CHECK(frame.counters().at("camera.updates") == 2);
    CHECK(frame.counters().at("camera.probes") == 2);
    CHECK(frame.counters().at("camera.blockedUpdates") == 2); // the second still grows back from 1.0
    CHECK(frame.counters().at("camera.modeSwitches") == 1);
}
