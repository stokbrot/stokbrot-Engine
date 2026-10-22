#pragma once

#include "stok/core/export.hpp"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Skeletons and poses (Task 7.8, decision 053). A pose is one JointTransform (local translation / rotation / scale relative to the parent
// joint) per joint. Conventions (docs/CONVENTIONS.md): right-handed, Y up, column-major GLM; a joint matrix is T * R * S, a model-space joint
// matrix is parent * local, and a skin matrix is model * inverseBind, so a vertex bound to a joint is skinned with `skin * bindPosition`.
//
//   auto skeleton = Skeleton::create({"root", "arm"}, {-1, 0}, bindPose, &error);
//   std::vector<glm::mat4> skin(skeleton->jointCount());
//   skeleton->skinMatrices(localPose, skin);        // upload to the GPU skinning palette

namespace stok {

struct JointTransform {
    glm::vec3 translation{0.0f};
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
    glm::vec3 scale{1.0f};
};

STOK_API glm::mat4 toMatrix(const JointTransform &transform);
// Blend of two transforms: lerp of translation and scale, slerp (shortest way) of rotation. t is not clamped.
STOK_API JointTransform blend(const JointTransform &a, const JointTransform &b, float t);

class STOK_API Skeleton {
  public:
    static constexpr size_t MAX_JOINTS = 256; // the GPU skin palette size

    // Parents must come before their children (parent < index, -1 = root; any number of roots), names must be non-empty and unique, the bind
    // pose finite with non-zero scale (rotations are normalised). nullopt and a message otherwise.
    static std::optional<Skeleton> create(std::vector<std::string> names, std::vector<int32_t> parents, std::vector<JointTransform> bindPose, std::string *error = nullptr);

    size_t jointCount() const { return names_.size(); }
    const std::string &name(size_t joint) const { return names_[joint]; }
    int32_t parent(size_t joint) const { return parents_[joint]; }
    std::optional<size_t> jointIndex(std::string_view name) const;
    std::span<const JointTransform> bindPose() const { return bindPose_; }
    std::span<const glm::mat4> inverseBind() const { return inverseBind_; }
    bool isInSubtree(size_t joint, size_t root) const; // joint == root or a descendant of it

    // Both need local.size() == out.size() == jointCount() (false otherwise, nothing written).
    bool localToModel(std::span<const JointTransform> local, std::span<glm::mat4> model) const;
    bool skinMatrices(std::span<const JointTransform> local, std::span<glm::mat4> out) const; // model * inverseBind

  private:
    std::vector<std::string> names_;
    std::vector<int32_t> parents_;
    std::vector<JointTransform> bindPose_;
    std::vector<glm::mat4> inverseBind_;
};

// Per joint weight 0..1: how much of a layer reaches each joint.
struct STOK_API AnimationMask {
    std::vector<float> weights;

    static AnimationMask all(const Skeleton &skeleton, float weight = 1.0f);
    // weight on `root` and everything below it, 0 elsewhere; nullopt for an unknown joint name.
    static std::optional<AnimationMask> subtree(const Skeleton &skeleton, std::string_view root, float weight = 1.0f);
};

} // namespace stok
