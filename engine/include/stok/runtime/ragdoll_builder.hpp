#pragma once

#include "stok/anim/skeleton.hpp"
#include "stok/core/export.hpp"
#include "stok/physics/physics_world.hpp"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <span>
#include <string>
#include <unordered_map>
#include <vector>

// Ragdoll description from a skeleton (Task 13.4, decision 133).
//
// One capsule per joint that has a child (its bone runs from the joint to its main child: the child with the biggest subtree, so a pelvis
// follows the spine). Bones shorter than 2 cm and leaf joints get no body; a joint without a body hangs on the nearest ancestor that has one.
// Radius is 0.2 of the bone length clamped to 3..12 cm. Swing and twist limits come from the joint name (spine/neck/head, arm/shoulder/leg
// with thigh/hip, forearm/calf/shin/knee, else 45 degrees swing and +-30 degrees twist). A project can change any of it per joint in
// project://ragdoll/<name>.ragdoll (Ragdoll::config):
//   { "friction": 0.6, "jointFriction": 0.5, "driveTorque": 120,
//     "joints": { "forearm_L": { "radius": 0.04, "swing": 80, "twistMin": -5, "twistMax": 5, "mass": 2, "exclude": false } } }

namespace stok {

struct RagdollJointOverride {
    float radius = -1.0f; // < 0 = automatic
    float swing = -1.0f;
    float twistMin = 1000.0f; // > 180 = automatic
    float twistMax = 1000.0f;
    float mass = -1.0f;
    bool exclude = false; // no body for this joint
};

struct RagdollOverrides {
    std::unordered_map<std::string, RagdollJointOverride> joints;
    float friction = -1.0f; // < 0 = the PhysicsRagdollDesc default
    float jointFriction = -1.0f;
    float driveTorque = -1.0f;
};

struct RagdollBuild {
    PhysicsRagdollDesc desc;
    std::vector<size_t> jointOfBody;     // skeleton joint of each body
    std::vector<glm::quat> restOffset;   // conj(body rotation) * joint world rotation, at creation
    std::vector<glm::vec3> jointInBody;  // the joint's position in the body's frame, at creation
};

// false and a message when the text is not valid or a value is out of range.
STOK_API bool parseRagdollOverrides(const std::string &text, RagdollOverrides *out, std::string *error);

// `model` is the pose in model space (Skeleton::localToModel), `entityWorld` puts the model into the world. False and a message when no joint
// qualifies for a body or a number is not finite.
STOK_API bool buildRagdoll(const Skeleton &skeleton, std::span<const glm::mat4> model, const glm::mat4 &entityWorld, const RagdollOverrides &overrides, RagdollBuild *out,
                           std::string *error);

} // namespace stok
