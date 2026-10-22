#pragma once

#include "stok/core/export.hpp"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cstdint>
#include <functional>
#include <optional>

// Camera rig (Task 7.7, decision 052): a first-person and a third-person (spring arm) camera around a followed character, with switching.
// Pure maths in core: collision comes in through a CameraProbe (PhysicsWorld::cameraProbe builds one from sphere casts), so the rig
// knows nothing about physics, scenes or the renderer. The caller feeds it the character's feet and eye height, look input and dt once per
// frame and gets a pose plus the visibility the character's meshes need for this view:
//   FirstPerson: eye at the character's eyes; the body is hidden from the owner's view (MeshRenderer::hiddenFromOwner), the arms are shown
//                (ownerOnly).
//   ThirdPerson: the camera sits `armLength` behind the pivot (eye point, moved `shoulderOffset` to the right); the arm is cut short by what a
//                sphere of `probeRadius` hits on the way, and grows back at `zoomOutSpeed`. The body is visible, the arms are not.
// Conventions (docs/CONVENTIONS.md): Y up, the camera looks down -Z at yaw = pitch = 0; positive yaw turns left, positive pitch looks up.
//
//   CameraRig rig;                                                       // defaults are a sensible shooter camera
//   rig.setMode(CameraMode::ThirdPerson);                                // keeps yaw, pitch and the followed position
//   const CameraRigPose pose = rig.update({feet, 1.6f}, {dYaw, dPitch}, dt, probe);

namespace stok {

class FrameStats;

enum class CameraMode : uint8_t { FirstPerson, ThirdPerson };

struct CameraRigConfig {
    float armLength = 3.0f;       // third person: distance from the pivot to the camera when nothing is in the way (> 0)
    float minArmLength = 0.25f;   // never closer than this, even in a wall (0 <= minArmLength <= armLength)
    float probeRadius = 0.2f;     // radius of the sphere that is swept along the arm (> 0)
    float shoulderOffset = 0.0f;  // third person: pivot moved to the right of the character by this much (metres, may be negative)
    float zoomOutSpeed = 6.0f;    // m/s at which a shortened arm grows back (> 0); it shortens at once
    float minPitch = -1.4835299f; // -85 degrees
    float maxPitch = 1.4835299f;  // +85 degrees
};

// What the rig follows: the character's feet and the height of its eyes above them (pass the crouched height while crouching).
struct CameraRigTarget {
    glm::vec3 feet{0.0f};
    float eyeHeight = 1.6f;
};

// Distance the centre of a sphere of `radius` can travel from `origin` along the unit vector `direction` (at most maxDistance) before it
// touches something; nullopt if the whole way is free.
using CameraProbe = std::function<std::optional<float>(const glm::vec3 &origin, const glm::vec3 &direction, float maxDistance, float radius)>;

struct CameraRigPose {
    glm::vec3 position{0.0f};
    glm::quat orientation{1.0f, 0.0f, 0.0f, 0.0f};
    glm::vec3 forward{0.0f, 0.0f, -1.0f};
    glm::vec3 pivot{0.0f}; // the point the camera orbits / looks from (the character's eyes, plus the shoulder offset in third person)
    float yaw = 0.0f;
    float pitch = 0.0f;
    float armLength = 0.0f; // current distance from the pivot to the camera (0 in first person)
    bool armBlocked = false; // the arm is shorter than armLength because of geometry
    CameraMode mode = CameraMode::FirstPerson;
    bool bodyHiddenFromOwner = true; // set MeshRenderer::hiddenFromOwner of the character's body to this
    bool armsVisible = true;         // the first-person arms (ownerOnly meshes) are drawn
};

struct CameraRigStats {
    int64_t updates = 0;
    int64_t probes = 0;
    int64_t blockedUpdates = 0; // updates in which the arm was shortened
    int64_t modeSwitches = 0;
};

class STOK_API CameraRig {
  public:
    explicit CameraRig(const CameraRigConfig &config = {});

    // Replaces the config; bad values (non-finite, armLength <= 0, minArmLength outside [0, armLength], probeRadius <= 0, zoomOutSpeed <= 0,
    // minPitch > maxPitch) are refused and the old config stays. The current pitch is clamped to the new range.
    bool setConfig(const CameraRigConfig &config);
    const CameraRigConfig &config() const { return config_; }

    // Switching keeps yaw, pitch and the followed position; only where the camera sits and the visibility change. Returns false if unchanged.
    bool setMode(CameraMode mode);
    bool toggleMode();
    CameraMode mode() const { return mode_; }

    // Absolute look; pitch is clamped to the config range, yaw wrapped into (-pi, pi]. Non-finite values are ignored.
    void setLook(float yaw, float pitch);
    float yaw() const { return yaw_; }
    float pitch() const { return pitch_; }

    // One frame: adds the look deltas (radians), recomputes the pose. probe may be empty (nothing blocks the arm). Non-finite input or
    // dt <= 0 or dt > 1 leaves the rig unchanged and returns the previous pose.
    const CameraRigPose &update(const CameraRigTarget &target, const glm::vec2 &lookDelta, float dt, const CameraProbe &probe = {});
    const CameraRigPose &pose() const { return pose_; }

    const CameraRigStats &stats() const { return stats_; }
    // Sets camera.updates, camera.probes, camera.blockedUpdates, camera.modeSwitches.
    void reportStats(FrameStats &frameStats) const;

  private:
    void fillVisibility();

    CameraRigConfig config_;
    CameraMode mode_ = CameraMode::FirstPerson;
    float yaw_ = 0.0f;
    float pitch_ = 0.0f;
    float arm_ = 0.0f;       // current third-person arm length
    bool armValid_ = false;  // false after a switch to third person: the next update takes the probed length at once
    CameraRigPose pose_;
    CameraRigStats stats_;
};

} // namespace stok
