#include "stok/core/camera_rig.hpp"

#include "stok/core/frame_stats.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"

#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <cmath>

namespace stok {

STOK_DEFINE_LOG_CATEGORY(CameraLog, "camera")

namespace {

bool finite(float v) { return std::isfinite(v); }
bool finite(const glm::vec3 &v) { return finite(v.x) && finite(v.y) && finite(v.z); }

bool valid(const CameraRigConfig &c) {
    return finite(c.armLength) && finite(c.minArmLength) && finite(c.probeRadius) && finite(c.shoulderOffset) && finite(c.zoomOutSpeed) && finite(c.minPitch) &&
           finite(c.maxPitch) && c.armLength > 0.0f && c.minArmLength >= 0.0f && c.minArmLength <= c.armLength && c.probeRadius > 0.0f && c.zoomOutSpeed > 0.0f &&
           c.minPitch <= c.maxPitch;
}

} // namespace

CameraRig::CameraRig(const CameraRigConfig &config) : config_(valid(config) ? config : CameraRigConfig{}) {
    if (!valid(config)) {
        STOK_LOG_WARN(CameraLog, "camera rig: invalid config, using the defaults");
    }
    fillVisibility();
}

bool CameraRig::setConfig(const CameraRigConfig &config) {
    if (!valid(config)) {
        STOK_LOG_WARN(CameraLog, "camera rig: config refused (non-finite, armLength <= 0, minArmLength out of range, probeRadius <= 0, zoomOutSpeed <= 0 or minPitch > maxPitch)");
        return false;
    }
    config_ = config;
    pitch_ = std::clamp(pitch_, config_.minPitch, config_.maxPitch);
    arm_ = std::min(arm_, config_.armLength);
    return true;
}

void CameraRig::fillVisibility() {
    pose_.mode = mode_;
    pose_.bodyHiddenFromOwner = mode_ == CameraMode::FirstPerson;
    pose_.armsVisible = mode_ == CameraMode::FirstPerson;
}

bool CameraRig::setMode(CameraMode mode) {
    if (mode == mode_) {
        return false;
    }
    mode_ = mode;
    armValid_ = false;
    ++stats_.modeSwitches;
    fillVisibility();
    STOK_LOG_DEBUG(CameraLog, "camera rig: {} person", mode == CameraMode::FirstPerson ? "first" : "third");
    return true;
}

bool CameraRig::toggleMode() { return setMode(mode_ == CameraMode::FirstPerson ? CameraMode::ThirdPerson : CameraMode::FirstPerson); }

void CameraRig::setLook(float yaw, float pitch) {
    if (!finite(yaw) || !finite(pitch)) {
        return;
    }
    yaw_ = std::remainder(yaw, glm::two_pi<float>());
    pitch_ = std::clamp(pitch, config_.minPitch, config_.maxPitch);
}

const CameraRigPose &CameraRig::update(const CameraRigTarget &target, const glm::vec2 &lookDelta, float dt, const CameraProbe &probe) {
    STOK_PROFILE_ZONE("CameraRig::update");
    if (!finite(target.feet) || !finite(target.eyeHeight) || !finite(lookDelta.x) || !finite(lookDelta.y) || !finite(dt) || dt <= 0.0f || dt > 1.0f) {
        return pose_;
    }
    ++stats_.updates;
    setLook(yaw_ + lookDelta.x, pitch_ + lookDelta.y);

    const glm::quat yawQuat = glm::angleAxis(yaw_, glm::vec3(0.0f, 1.0f, 0.0f));
    const glm::quat orientation = yawQuat * glm::angleAxis(pitch_, glm::vec3(1.0f, 0.0f, 0.0f));
    const glm::vec3 forward = orientation * glm::vec3(0.0f, 0.0f, -1.0f);
    const glm::vec3 eye = target.feet + glm::vec3(0.0f, target.eyeHeight, 0.0f);

    pose_.orientation = orientation;
    pose_.forward = forward;
    pose_.yaw = yaw_;
    pose_.pitch = pitch_;
    fillVisibility();
    if (mode_ == CameraMode::FirstPerson) {
        pose_.pivot = eye;
        pose_.position = eye;
        pose_.armLength = 0.0f;
        pose_.armBlocked = false;
        return pose_;
    }

    const glm::vec3 pivot = eye + yawQuat * glm::vec3(config_.shoulderOffset, 0.0f, 0.0f);
    const glm::vec3 back = -forward;
    float wanted = config_.armLength;
    if (probe) {
        ++stats_.probes;
        const std::optional<float> hit = probe(pivot, back, config_.armLength, config_.probeRadius);
        if (hit && finite(*hit)) {
            wanted = std::clamp(*hit, config_.minArmLength, config_.armLength);
        }
    }
    if (!armValid_ || wanted <= arm_) { // shortens at once, grows back smoothly
        arm_ = wanted;
    } else {
        arm_ = std::min(wanted, arm_ + config_.zoomOutSpeed * dt);
    }
    armValid_ = true;
    pose_.pivot = pivot;
    pose_.position = pivot + back * arm_;
    pose_.armLength = arm_;
    pose_.armBlocked = arm_ < config_.armLength - 1e-4f;
    if (pose_.armBlocked) {
        ++stats_.blockedUpdates;
    }
    return pose_;
}

void CameraRig::reportStats(FrameStats &frameStats) const {
    frameStats.setCounter("camera.updates", stats_.updates);
    frameStats.setCounter("camera.probes", stats_.probes);
    frameStats.setCounter("camera.blockedUpdates", stats_.blockedUpdates);
    frameStats.setCounter("camera.modeSwitches", stats_.modeSwitches);
}

} // namespace stok
