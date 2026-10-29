#pragma once

#include "stok/anim/skeleton.hpp"
#include "stok/core/export.hpp"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <functional>
#include <span>

// Inverse kinematics on a local pose (Task 13.3c, decision 132). Pure maths on a Skeleton and a pose, no world, no physics: the animation
// runtime calls these after Animator::update and before skinMatrices. All positions are in the model space of the skeleton.
//
//   applyTwoBone(skeleton, pose, hip, knee, ankle, target, pole, weight)   // analytic, two bones, a pole vector picks the bend side
//   applyLookAt(skeleton, pose, {neck, head}, {0, 0, 1}, target, weight)   // a chain of joints turns its forward axis to the target
//   applyFootIK(skeleton, pose, config, state, modelToWorld, probe, dt)    // pelvis offset + both legs onto the ground the probe finds

namespace stok {

struct STOK_API TwoBoneSolution {
    bool valid = false;   // false: a bone has no length
    bool reached = false; // false: the target was out of reach, the limb is stretched towards it (or too close to fold)
    glm::quat rootDelta{1.0f, 0.0f, 0.0f, 0.0f}; // model space rotations of the root and the middle joint
    glm::quat midDelta{1.0f, 0.0f, 0.0f, 0.0f};
    glm::vec3 mid{0.0f}; // where the middle joint and the end end up
    glm::vec3 end{0.0f};
};

// root -> mid -> end are the three joint positions. The elbow/knee ends up in the plane of root, target and `pole` on the pole's side.
STOK_API TwoBoneSolution solveTwoBone(const glm::vec3 &root, const glm::vec3 &mid, const glm::vec3 &end, const glm::vec3 &target, const glm::vec3 &pole);

// Applies the solution to `pose`: mid must be a child of root and end a child of mid. `weight` 0..1 blends the end towards the target.
// Returns false (pose untouched) for a bad chain or a limb without length; `reached` tells whether the target could be reached.
STOK_API bool applyTwoBone(const Skeleton &skeleton, std::span<JointTransform> pose, size_t root, size_t mid, size_t end, const glm::vec3 &target,
                           const glm::vec3 &pole, float weight, bool *reached = nullptr);

// Turns the joints of `chain` (parent first) so that the local `forward` axis of each points at `target`; every joint takes an equal share of
// what is left, so weight 1 ends on the target. `maxAngle` (radians) limits what one joint may turn.
STOK_API bool applyLookAt(const Skeleton &skeleton, std::span<JointTransform> pose, std::span<const size_t> chain, const glm::vec3 &forward,
                          const glm::vec3 &target, float weight, float maxAngle = 3.14159265f);

struct FootIKConfig {
    size_t pelvis = 0;
    size_t legs[2][3] = {{0, 0, 0}, {0, 0, 0}}; // hip, knee, ankle of both legs
    float weight = 1.0f;
    float rayUp = 0.5f;     // the ray starts this far above the character's origin height
    float maxDrop = 0.4f;   // the ground may be this far below the origin height ...
    float maxRaise = 0.4f;  // ... or above it
    float smooth = 15.0f;   // 1/s, how fast the offsets follow
    bool alignFeet = true;  // turn the ankle to the ground normal
};

struct FootIKState {
    float pelvis = 0.0f; // smoothed offsets (world Y)
    float foot[2] = {0.0f, 0.0f};
};

// World-space ground probe: a ray from `origin` straight down for `maxDistance`; true with the hit point and normal.
using GroundProbe = std::function<bool(const glm::vec3 &origin, float maxDistance, glm::vec3 &position, glm::vec3 &normal)>;

// The ground under each ankle, compared with the height of the character's origin, moves the pelvis down to the lower foot and puts each foot on
// its ground. Returns the number of two-bone solves done (0..2).
STOK_API int applyFootIK(const Skeleton &skeleton, std::span<JointTransform> pose, const FootIKConfig &config, FootIKState &state,
                         const glm::mat4 &modelToWorld, const GroundProbe &probe, float dt);

} // namespace stok
