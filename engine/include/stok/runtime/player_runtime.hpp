#pragma once

#include "stok/core/camera_rig.hpp"
#include "stok/core/cvar.hpp"
#include "stok/core/export.hpp"
#include "stok/platform/input.hpp"
#include "stok/platform/input_actions.hpp"
#include "stok/runtime/physics_runtime.hpp"
#include "stok/scene/components.hpp"
#include "stok/scene/world.hpp"

#include <glm/glm.hpp>

#include <functional>
#include <optional>
#include <string>
#include <unordered_map>

// The player: input actions drive a CharacterController, a CameraRig follows it (Task 9.2, decision
// 068).
//
//   registerPlayerCVars(cvars);                    // input.mouse_sensitivity, input.invert_y,
//   camera.fov (saved) stok::PlayerRuntime player(world, physics); player.install(); //
//   PreSimulation "player_create", Physics "player_move", Presentation "player_camera"
//   // once per rendered frame, after the scripted / real input of the frame is applied:
//   actionState.update(input); player.setActions(&actionState);
//   player.setSettings(readPlayerSettings(cvars));
//   // before every fixed tick: player.setTickInput(input.consumeForTick());
//
// player_create: makes a physics character for every CharacterController that has none (feet = the
// entity's Transform position) and drops the ones of entities that lost the component or died.
// player_move (after physics_step): for a `playerControlled` entity the actions Move (axis2d, x
// right / y forward), Run, Crouch (held) and Jump (press edge of the tick) become the character's
// input, relative to the camera rig's yaw; the character's feet are written back to the Transform.
// Without an ActionState the character stands still. player_camera (Presentation, once per frame):
// the rig takes the Look action (radians, scaled by the sensitivity, y flipped by invert_y),
// follows the character (eyes 0.2 m below the top of the capsule, so crouching lowers the camera),
// writes position and orientation to the entity with the CameraRig and the cvar fov to its
// CameraComponent::fovY (viewModelFovY is not touched), and turns the character entity to the yaw.
// Look sign: moving the mouse right turns right, moving it up looks up.

namespace stok {

class FrameStats;

STOK_API void registerPlayerCVars(CVarRegistry &registry); // once; a second call does nothing

struct PlayerSettings {
    float mouseSensitivity =
        1.0f; // multiplies the Look action (the input map's scale is radians per mouse count)
    bool invertY = false;
    float fovDegrees = 75.0f; // vertical
};
STOK_API PlayerSettings readPlayerSettings(const CVarRegistry &registry);

struct PlayerRuntimeStats {
    int64_t charactersCreated = 0;
    int64_t charactersDestroyed = 0;
    int64_t moveUpdates = 0; // character updates driven by actions
    int64_t jumps = 0;       // jump requests handed to the character
    int64_t cameraUpdates = 0;
    int64_t footsteps = 0;
    int64_t customUpdates = 0; // steps of customMovement characters
};

class STOK_API PlayerRuntime {
public:
    // `world` and `physics` must outlive the runtime.
    PlayerRuntime(World &world, PhysicsRuntime &physics);
    ~PlayerRuntime();
    PlayerRuntime(const PlayerRuntime &) = delete;
    PlayerRuntime &operator=(const PlayerRuntime &) = delete;

    void install(); // once, before the first tick
    void setActions(const ActionState *actions) {
        actions_ = actions;
    } // must outlive the runtime or be reset to null first
    void setTickInput(const TickInput &tick) { tick_ = tick; }
    void setSettings(const PlayerSettings &settings) { settings_ = settings; }
    // Footsteps (Task 9.3): after every `stride` (or `runStride` while Run is held) metres walked
    // on the ground, the callback gets the surface name of the ground under the feet, the feet
    // position and whether the player runs. Not called in the air or without a callback.
    using FootstepCallback =
        std::function<void(const std::string &surface, const glm::vec3 &feet, bool running)>;
    void setFootsteps(FootstepCallback callback, float stride, float runStride) {
        footstep_ = std::move(callback);
        stride_ = stride;
        runStride_ = runStride;
    }

    // True if the world has a PlayerCamera (the player does not need the fly camera then).
    bool hasRig() const;
    // The rig's look, for the facade (yaw turns left, pitch looks up).
    // The physics body of the entity's character (invalid if it has none): a character is not an
    // entity body, so shooters pass this to raycasts
    PhysicsBodyId characterBodyOf(Entity entity) const;
    // Task 13.1: forget the rig's look so the next camera update takes the yaw of the character's
    // entity again (the editor's Play starts over).
    void resetRig() {
        rig_.setLook(0.0f, 0.0f);
        rigBound_ = false;
    }
    // Task 13.3d (decision 124): characters with customMovement. The velocity is the full 3D velocity used for every
    // following tick (after each step it becomes the velocity the character really had, so game code can read it, change it and set it back).
    bool setCharacterVelocity(Entity entity, const glm::vec3 &velocity);
    std::optional<PhysicsCharacterState> characterStateOf(Entity entity) const;
    bool teleportCharacter(Entity entity, const glm::vec3 &feet);
    glm::vec2 lookAngles() const { return {rig_.yaw(), rig_.pitch()}; }
    // Turns the look by a delta (radians, yaw turns left, pitch looks up; pitch stays clamped).
    // Weapon recoil (Task 9.8) kicks and recovers with it.
    void addLook(float yaw, float pitch) { rig_.setLook(rig_.yaw() + yaw, rig_.pitch() + pitch); }

    // The three systems' bodies, public for tests.
    void createCharacters();
    void move(double dt);
    void updateCamera(double dt);

    PlayerRuntimeStats stats() const { return stats_; }
    // player.characters, player.charactersCreated, .charactersDestroyed, .moveUpdates, .jumps,
    // .cameraUpdates, plus camera.* of the rig.
    void publishStats(FrameStats &out) const;

private:
    void destroyCharacter(Entity entity);

    World &world_;
    PhysicsRuntime &physics_;
    std::unordered_map<uint32_t, PhysicsCharacterId> characters_; // by entity id
    std::unordered_map<uint32_t, glm::vec3> velocities_; // by entity id: customMovement velocity, or the smoothed horizontal one
    EventBus::Subscription destroyed_;
    CameraRig rig_;
    bool rigBound_ = false;  // yaw was taken from the followed entity once
    float armLength_ = 0.0f; // the config the rig has now
    float shoulderOffset_ = 0.0f;
    const ActionState *actions_ = nullptr;
    TickInput tick_;
    PlayerSettings settings_;
    FootstepCallback footstep_;
    float stride_ = 2.2f;
    float runStride_ = 3.0f;
    float stepDistance_ = 0.0f; // walked since the last step
    bool installed_ = false;
    PlayerRuntimeStats stats_;
};

} // namespace stok
