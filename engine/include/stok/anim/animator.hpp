#pragma once

#include "stok/anim/clip.hpp"
#include "stok/anim/skeleton.hpp"
#include "stok/core/export.hpp"

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Animator (Task 7.8, decision 053): layers of small state machines over a shared skeleton and clip set.
//
//   * A layer has states (a clip, a speed, loop or hold the last frame) and transitions between them. A transition fires when every condition
//     on the animator's parameters holds (and, with exitTime, the state has played that far), crossfading over `duration` seconds. Transitions
//     are tried in declaration order each update; `from` empty means "from any state". A new transition during a crossfade freezes the
//     blended pose and fades from that one.
//   * A state is either one clip or a blend space (AnimBlendDesc): several clips weighted by two float parameters, e.g. walk / run by speed.
//   * Layer 0 is the base (always Override, full weight, whole body). Later layers are applied on top in order: Override blends towards the
//     layer's pose, Additive adds its difference from the bind pose; `maskRoot` limits a layer to a joint and everything below it.
//   * Parameters: Float, Bool and Trigger. A trigger set before update() is seen by that update only and then cleared.
//   * Events: clip events whose time the playhead passed during update() are listed in events() (from every state that is playing, also
//     the one being faded out), also across loop wraps.
//
//   Animator::create(skeleton, clips, desc, &error)->update(dt);  animator->skinMatrices(palette);

namespace stok {

class FrameStats;

enum class AnimParamType : uint8_t { Float, Bool, Trigger };

struct AnimParamDesc {
    std::string name;
    AnimParamType type = AnimParamType::Float;
    float defaultValue = 0.0f; // Bool: 0 = false
};

enum class AnimCompare : uint8_t { Greater, Less, GreaterEqual, LessEqual, Equal, NotEqual, IsTrue, IsFalse, Triggered };

struct AnimCondition {
    std::string parameter;
    AnimCompare compare = AnimCompare::Greater;
    float value = 0.0f; // the right-hand side of the float comparisons
};

// A blend space state (Task 13.3a, decision 130): the clips of `samples` play together, weighted by where the parameter pair (paramX, paramY)
// lies among the sample points (stok/anim/blend_space.hpp). paramY empty = 1D (the y of the samples is ignored). Phase is synchronised: every
// clip runs at the same normalised time, the state's length is the weighted mean of the clip lengths.
struct AnimBlendSample {
    std::string clip;
    float x = 0.0f;
    float y = 0.0f;
};

struct AnimBlendDesc {
    std::string paramX;
    std::string paramY;
    std::vector<AnimBlendSample> samples;
};

struct AnimStateDesc {
    std::string name;
    std::string clip;      // ignored when `blend` has samples
    float speed = 1.0f; // > 0
    bool loop = true;   // false: holds the last frame
    AnimBlendDesc blend; // samples non-empty: this state is a blend space
    bool rootMotion = false; // Task 13.3b: the root joint's (joint 0) horizontal move and yaw leave the pose and come out of rootMotion*()
};

struct AnimTransitionDesc {
    std::string from; // empty = any state
    std::string to;
    std::vector<AnimCondition> conditions; // all must hold; empty = always (use exitTime or it fires at once)
    float duration = 0.2f;                 // crossfade seconds, 0 = cut
    float exitTime = -1.0f;                // >= 0: also needs state time / clip duration >= exitTime
};

struct AnimLayerDesc {
    std::string name;
    std::vector<AnimStateDesc> states;
    std::vector<AnimTransitionDesc> transitions;
    std::string initialState;
    AnimLayerMode mode = AnimLayerMode::Override;
    float weight = 1.0f;
    std::string maskRoot; // empty = whole body
};

struct AnimatorDesc {
    std::vector<AnimParamDesc> parameters;
    std::vector<AnimLayerDesc> layers; // at least one
};

struct AnimFiredEvent {
    std::string name;
    std::string layer;
    std::string state;
    std::string clip;
    float time = 0.0f; // into the clip
};

struct AnimatorStats {
    int64_t updates = 0;
    int64_t clipSamples = 0;
    int64_t jointsEvaluated = 0;
    int64_t eventsFired = 0;
    int64_t transitions = 0;
    int64_t blendSpaceEvals = 0; // blend space states evaluated (sampled)
    int64_t rootMotionSegments = 0; // clip stretches whose root move was extracted (a loop wrap makes two)
};

class STOK_API Animator {
  public:
    // Checks everything it refers to: clips (found by AnimationClip::name, each with the skeleton's joint count), unique state / layer /
    // parameter names, transitions between existing states, conditions on existing parameters of a fitting type, speeds > 0, durations >= 0,
    // weights in [0, 1], layer 0 Override, mask roots that exist. nullptr and a message otherwise.
    static std::unique_ptr<Animator> create(std::shared_ptr<const Skeleton> skeleton, const std::vector<std::shared_ptr<const AnimationClip>> &clips, const AnimatorDesc &desc,
                                            std::string *error = nullptr);
    ~Animator();
    Animator(const Animator &) = delete;
    Animator &operator=(const Animator &) = delete;

    // false for an unknown name or a parameter of another type (setFloat: Float; setBool: Bool; trigger: Trigger).
    bool setFloat(std::string_view name, float value);
    bool setBool(std::string_view name, bool value);
    bool trigger(std::string_view name);
    float floatValue(std::string_view name) const; // 0 for unknown names; Bool / Trigger read 0 or 1
    bool setLayerWeight(std::string_view layer, float weight); // [0, 1]; refused for layer 0

    // Advances every layer by dt (finite, 0 < dt <= 1; false otherwise, nothing changes) and recomputes the pose.
    bool update(float dt);

    std::span<const JointTransform> pose() const;
    const Skeleton &skeleton() const; // for IK on a copy of the pose (Task 13.3c)
    bool skinMatrices(std::span<glm::mat4> out) const; // out.size() == joint count
    std::span<const AnimFiredEvent> events() const;    // of the last update

    size_t layerCount() const;
    std::string currentState(size_t layer) const;
    float stateTime(size_t layer) const;       // seconds into the current state's clip
    bool transitioning(size_t layer) const;
    float fadeProgress(size_t layer) const;    // 0..1 while transitioning, else 1

    // Root motion (Task 13.3b, decision 131) of the last update, from the base layer's states with rootMotion: the root joint's move in the
    // frame it faced at the start of each stretch (+Z = forward; clips are expected to start facing yaw 0), blended like the pose across
    // crossfades and blend spaces, loop wraps included. The same move is removed from the pose (horizontal translation and yaw; Y stays).
    bool usesRootMotion() const; // any state of the base layer has rootMotion
    glm::vec3 rootMotionTranslation() const;
    float rootMotionYaw() const; // radians about +Y, counter-clockwise seen from above

    const AnimatorStats &stats() const;
    // Sets anim.updates, anim.clipSamples, anim.jointsEvaluated, anim.events, anim.transitions, anim.blendspaces, anim.rootmotion.
    void reportStats(FrameStats &frameStats) const;

  private:
    Animator();
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace stok
