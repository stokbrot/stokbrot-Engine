#pragma once

#include "stok/anim/skeleton.hpp"
#include "stok/core/export.hpp"

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

// Animation clips, sampling and pose blending (Task 7.8, decision 053). A clip has one track per animated joint with separate translation,
// rotation and scale keys (times in seconds, strictly increasing, within [0, duration]); a channel without keys keeps the bind pose, a joint
// without a track too. Sampling interpolates linearly (rotations: slerp) and holds the first/last key outside the key range.

namespace stok {

struct AnimationEvent {
    float time = 0.0f; // seconds into the clip
    std::string name;
};

struct JointTrack {
    uint32_t joint = 0;
    std::vector<float> translationTimes;
    std::vector<glm::vec3> translations;
    std::vector<float> rotationTimes;
    std::vector<glm::quat> rotations;
    std::vector<float> scaleTimes;
    std::vector<glm::vec3> scales;
};

class STOK_API AnimationClip {
  public:
    // duration > 0 and finite; every track's joint < jointCount and used once; key times strictly increasing in [0, duration] with matching value counts;
    // rotations non-zero (normalised); events inside [0, duration] (they are sorted by time). nullopt and a message otherwise.
    static std::optional<AnimationClip> create(std::string name, float duration, std::vector<JointTrack> tracks, std::vector<AnimationEvent> events, size_t jointCount,
                                               std::string *error = nullptr);

    const std::string &name() const { return name_; }
    float duration() const { return duration_; }
    size_t jointCount() const { return trackOfJoint_.size(); }
    std::span<const AnimationEvent> events() const { return events_; }
    size_t keyCount() const; // all keys of all tracks

    // Writes one transform per joint (out.size() == skeleton.jointCount() == jointCount(), else false): the bind pose where the clip has no keys.
    // `time` is clamped to [0, duration].
    bool sample(const Skeleton &skeleton, float time, std::span<JointTransform> out) const;

    // Calls fn for every event passed when the playhead moves from t0 to t1 (t0 <= t1, both in [0, duration]): time in (t0, t1], or [t0, t1] if
    // includeStart (a state's first update). Looping callers split the window at the wrap themselves.
    void eventsBetween(float t0, float t1, bool includeStart, const std::function<void(const AnimationEvent &)> &fn) const;

  private:
    std::string name_;
    float duration_ = 0.0f;
    std::vector<JointTrack> tracks_;
    std::vector<int32_t> trackOfJoint_; // -1 = none
    std::vector<AnimationEvent> events_;
};

// out[j] = blend(a[j], b[j], t); all spans the same size (false otherwise).
STOK_API bool blendPoses(std::span<const JointTransform> a, std::span<const JointTransform> b, float t, std::span<JointTransform> out);

enum class AnimLayerMode : uint8_t {
    Override, // out = blend(base, layer, weight * mask)
    Additive  // out = base + (layer - bind pose) * weight * mask
};

// Applies `layer` on top of `base` in place. weight in [0, 1]; mask.weights empty = everywhere.
STOK_API bool applyLayer(const Skeleton &skeleton, std::span<JointTransform> base, std::span<const JointTransform> layer, AnimLayerMode mode, float weight, const AnimationMask &mask);

} // namespace stok
