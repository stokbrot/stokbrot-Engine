#pragma once

#include "stok/anim/ik.hpp"
#include "stok/asset/asset_manager.hpp"
#include "stok/core/export.hpp"
#include "stok/core/vfs.hpp"
#include "stok/scene/world.hpp"

#include <memory>
#include <string>

// Animation in the world (Task 9.4, decision 070): entities with an Animator (components.hpp) next to a MeshRenderer whose model is skinned play
// the model's clips and get a SkinPose, which the extraction (SceneRuntime) puts into the render list.
//
//   stok::AnimationRuntime animation(world, assets, vfs);
//   animation.install();      // Presentation "animate"; install it after SceneRuntime::install so the pose is ready for the extraction
//
// Every frame (Presentation, the frame's dt times Animator::speed): a binding is made once the model is Ready (skeleton, clips and Animator from
// the controller file or the single-clip default), AnimatorInput (facade setAnimFloat / setAnimBool / triggerAnim) is applied, the animator
// updates, SkinPose is filled, and every clip event that fired is published as AnimationEventFired (the player forwards it as a GameEvent).
// An entity whose model or controller cannot be used logs one warning and keeps its bind pose.
//
// Controller file, project://anim/<name>.json (all keys optional except the layers' states):
//   { "parameters": [ { "name": "speed", "type": "float" | "bool" | "trigger", "default": 0 } ],
//     "layers": [ { "name": "base", "mode": "override" | "additive", "weight": 1, "maskRoot": "", "initial": "idle",
//                   "states": [ { "name": "idle", "clip": "Idle", "speed": 1, "loop": true } ],
//                   "transitions": [ { "from": "idle", "to": "walk", "duration": 0.2, "exitTime": -1,
//                                      "conditions": [ { "parameter": "speed", "compare": "greater", "value": 0.1 } ] } ] } ],
//   A state can be a blend space instead of a clip (Task 13.3a): { "name": "move", "blend": { "x": "speed", "y": "strafe" (omit for 1D),
//     "samples": [ { "clip": "Walk", "x": 1.5, "y": 0 }, ... ] } }; x and y name float parameters, the samples sit at points of that plane.
//     "events": [ { "clip": "Walk", "time": 0.25, "name": "footstep" } ] }
// compare: greater, less, greaterEqual, lessEqual, equal, notEqual, isTrue, isFalse, triggered. See anim/animator.hpp for the semantics.

namespace stok {

class FrameStats;

struct AnimationEventFired {
    Entity entity = entt::null;
    std::string name;  // the event's name from the controller file
    std::string clip;
};

struct AnimationRuntimeStats {
    int64_t animators = 0;       // bound right now
    int64_t created = 0;         // bindings made so far
    int64_t failed = 0;          // entities whose model or controller could not be used
    int64_t updates = 0;         // Animator::update calls
    int64_t eventsPublished = 0; // AnimationEventFired
    int64_t inputsApplied = 0;   // facade parameters and triggers consumed
    int64_t inputsRejected = 0;  // unknown name or wrong type
    int64_t clipSamples = 0;
    int64_t jointsEvaluated = 0;
    int64_t transitions = 0;
    int64_t blendSpaces = 0; // blend space states evaluated
    int64_t rootMotion = 0;  // clip stretches whose root move was extracted (Task 13.3b)
    int64_t ikSolves = 0;    // two-bone solves and look-at chains done (IKTarget, FootIK; Task 13.3c)
    int64_t rootApplied = 0; // updates in which an entity's root motion was handed on (Transform, controller or game code)
};

class STOK_API AnimationRuntime {
  public:
    // `world`, `assets` and `vfs` must outlive the runtime.
    AnimationRuntime(World &world, AssetManager &assets, Vfs &vfs);
    ~AnimationRuntime(); // releases every model reference it made

    AnimationRuntime(const AnimationRuntime &) = delete;
    AnimationRuntime &operator=(const AnimationRuntime &) = delete;

    void install(); // once
    // FootIK needs the ground: a world-space ray straight down (the player gives it the physics world). Without one FootIK does nothing.
    void setGroundProbe(GroundProbe probe) { groundProbe_ = std::move(probe); }
    void update(double dt); // the system's body, public so a test can call it without a schedule

    // The animator of an entity (null before its binding exists), for tests and tools.
    class Animator *animatorOf(Entity entity);

    AnimationRuntimeStats stats() const { return stats_; }
    // anim.updates, anim.clipSamples, anim.jointsEvaluated, anim.events, anim.transitions, anim.blendspaces, anim.ik.solves (summed over the animators) and anim.runtime.*
    void publishStats(FrameStats &out) const;

  private:
    World &world_;
    AssetManager &assets_;
    Vfs &vfs_;
    bool installed_ = false;
    GroundProbe groundProbe_;
    AnimationRuntimeStats stats_;
};

} // namespace stok
