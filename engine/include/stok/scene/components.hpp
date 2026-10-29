#pragma once

#include "stok/core/guid.hpp"
#include "stok/scene/world.hpp"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <memory>
#include <string>
#include <utility>
#include <vector>

// Core components (Task 4.2). Plain data only; the logic lives in systems (transform.hpp). Every
// entity can have any of them.

namespace stok {

struct Name {
    std::string value;
};

// The stable identity of an entity across save and load (scene files reference entities by this
// GUID).
struct IdComponent {
    Guid guid;
};

// Local transform, relative to the parent (or the world for a root). Rotation is a unit quaternion,
// scale is per axis.
struct Transform {
    glm::vec3 position{0.0f};
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
    glm::vec3 scale{1.0f};

    friend bool operator==(const Transform &, const Transform &) = default;
};

// Written by the transform update, never by hand. `previous` is the world matrix at the start of
// the current fixed tick, the renderer interpolates between it and `world`. `applied` is the local
// transform `world` was computed from (change detection).
struct WorldTransform {
    glm::mat4 world{1.0f};
    glm::mat4 previous{1.0f};
    Transform applied;
    bool computed = false; // false until the first update; that one also sets previous = world
};

// Tree links; entities without this component are roots without children. Use setParent() to change
// them, never write them directly.
struct Hierarchy {
    Entity parent = entt::null;
    Entity firstChild = entt::null;
    Entity nextSibling = entt::null;
    Entity prevSibling = entt::null;
};

// Render components (Task 4.3b). Assets are referenced by GUID; the `runtime` module resolves them
// (decision 026).
struct MeshRenderer {
    Guid model; // a cooked model; a GUID that cannot be loaded draws the asset manager's fallback
                // cube
    Guid material; // Task 13.7: a cooked material that replaces every material slot of the model (null = the model's own)
    bool castsShadow = true;
    bool shadowOnly = false;      // casts a shadow but is not drawn in the colour pass
    bool ownerOnly = false;       // first-person arms: only the owner's view sees it
    bool hiddenFromOwner = false; // the player's own body: everybody but the owner sees it
    int owner = 0;                // Task 5.9: whose view ownerOnly / hiddenFromOwner refer to (the
                                  // CameraComponent::owner of that view); 0 = nobody
    // Task 11.9a (decision 103): the baked lightmap of this instance (an index the lightmap baker
    // assigns, -1 = none) and where the model's lightmap UVs sit inside it: (scaleX, scaleY,
    // offsetX, offsetY), so uv = uv1 * scale + offset. Nothing reads them before Task 11.9c.
    int lightmap = -1;
    glm::vec4 lightmapScaleOffset{1.0f, 1.0f, 0.0f, 0.0f};
};

// A perspective camera looking down the entity's -Z. The renderer draws from the active one with
// the lowest entity id; the aspect ratio comes from the render target. Camera entities are not
// interpolated: they are moved per frame, by the camera rig in Presentation.
struct CameraComponent {
    float fovY = 1.0471976f; // radians, vertical, 60 degrees
    float nearPlane = 0.1f;
    float farPlane = 100.0f;
    bool active = true;
    int owner = 0; // Task 5.9: the owner of this view (see MeshRenderer::owner); 0 = none
    float viewModelFovY = 0.0f; // Task 5.9: field of view of the view-model pass (first-person
                                // arms), radians; 0 = fovY
    // Task 13.2b (decision 129): the lens for render.dof, metres and an f-number
    float focusDistance = 10.0f;
    float focalLength = 0.05f;
    float aperture = 2.8f;
};

enum class LightKind : uint8_t { Directional, Point, Spot };

// Position and direction (-Z) come from the entity's transform. Stored in the render list, not
// shaded before Phase 5.
struct LightComponent {
    LightKind kind = LightKind::Point;
    glm::vec3 color{1.0f};
    float intensity = 1.0f;
    float range = 10.0f;
    bool castsShadows = false;
};

// A box-projected decal (Task 11.5, decision 096): the entity's transform places the box (local +Z
// = the surface normal it is stuck on, the picture is projected along -Z), `size` is the box in
// metres (x, y: the picture, z: how deep the projection reaches into the surface and out of it).
// The runtime hands the decals to the renderer oldest first (`serial` ascending), the renderer
// keeps the newest render.decals.max of them.
struct Decal {
    Guid material; // a material asset (base colour, normal and metallic-roughness maps; alpha =
                   // coverage); empty = the built-in bullet hole
    glm::vec3 size{0.5f, 0.5f, 0.3f};
    glm::vec4 color{1.0f};  // tint (rgb) and opacity (a)
    float fadeAngle = 1.2f; // radians: the decal fades out where the surface turns more than this
                            // away from its normal
    float fadeDistance = 60.0f; // metres from the camera where it has faded out
    float normalStrength = 1.0f;
    int64_t serial = 0; // spawn order (the facade counter); lower = older
};

// A box reflection probe (Task 11.8a, decision 100): the entity's world position is where the scene
// is captured from and the centre of the influence box (axis-aligned in world space: the rotation
// and scale of the entity are ignored). `extents` is the half size of the box in metres. The
// renderer bakes the probe once when the scene shows up and again when a field or the position
// changes (Renderer::requestProbeBake does it on demand).
struct ReflectionProbe {
    glm::vec3 extents{5.0f, 5.0f, 5.0f};
    float blendDistance = 1.0f; // metres inside the faces of the box over which the probe fades
                                // into the global environment
    int resolution = 128; // side of the captured faces (32 .. 512); the prefiltered map is 128
    int importance = 0;   // overlapping probes: higher wins, equal ones are mixed
};

// A box of volumetric fog (Task 11.10, decision 106): the entity's transform places and rotates the
// box, `size` is its full size in metres before the entity's scale. Adds `density` (1/m) of fog of
// `color` inside, fading out over `blendDistance` metres from the faces.
struct FogVolume {
    glm::vec3 size{10.0f, 5.0f, 10.0f};
    glm::vec3 color{1.0f, 1.0f, 1.0f};
    float density = 0.1f;
    float blendDistance = 1.0f;
};

// A box of color grading (Task 13.2a, decision 125): the entity's transform places the box, `size` is its full size in metres. The
// camera inside blends the grade in over `blendDistance` metres from the faces (the global render.grading.* cvars are the base).
struct PostVolume {
    glm::vec3 size{10.0f, 5.0f, 10.0f};
    float blendDistance = 1.0f;
    int priority = 0; // overlapping volumes: applied in ascending priority, each blended over the previous result
    float temperature = 0.0f;
    float tint = 0.0f;
    glm::vec3 lift{0.0f};
    glm::vec3 gamma{1.0f};
    glm::vec3 gain{1.0f};
    float contrast = 1.0f;
    float saturation = 1.0f;
};

// A reverb room (Task 13.9, decision 135): the entity's transform places it; `size` is the full box size in metres, or the sphere's
// diameter (size.x) with `sphere`. The listener inside sends the sounds to the reverb with `send` (faded in over `blendDistance` from the
// surface); overlapping zones: the strongest wins.
struct ReverbZone {
    glm::vec3 size{8.0f, 4.0f, 8.0f};
    bool sphere = false;
    float blendDistance = 1.0f;
    float roomSize = 0.6f;
    float damping = 0.5f;
    float wet = 0.35f;
    float send = 0.6f;
};

// A GPU particle emitter (Task 11.6, decision 097): the entity's transform places it, the effect
// points along local +Z. `effect` is the name of a project://particles/<name>.json; an unknown name
// emits nothing. The burst of the effect fires when the entity first shows up in a frame.
struct ParticleEmitter {
    std::string effect;
    float rateScale = 1.0f; // multiplies the effect's rate
    int64_t serial = 0; // identity of one spawned effect (the facade counter; 0 = the entity's own
                        // id): a new serial fires the burst again
};

// Physics components (Task 9.1, decision 067). The `runtime` module (PhysicsRuntime) turns them
// into bodies of the physics world; this module only holds the data. A Collider alone is a static
// body (a trigger one is kinematic, in the "trigger" layer); a RigidBody next to it says how it
// moves.
enum class BodyKind : uint8_t { Static, Kinematic, Dynamic };
struct RigidBody {
    BodyKind kind = BodyKind::Dynamic;
    float mass = 0.0f; // kg, 0 = from the volume at 1000 kg/m^3
    float friction = 0.5f;
    float restitution = 0.0f;
    float linearDamping = 0.0f;
    float angularDamping = 0.05f;
    float gravityFactor = 1.0f;
};

enum class ColliderShape : uint8_t { Box, Sphere, Capsule };
// Sizes are local: the entity's scale multiplies them when the body is made. Box: halfExtents;
// sphere: radius; capsule: radius and halfHeight (half the straight part along local Y).
struct Collider {
    ColliderShape shape = ColliderShape::Box;
    glm::vec3 halfExtents{0.5f};
    float radius = 0.5f;
    float halfHeight = 0.5f;
    std::string layer;    // empty = the default of the body kind (see physics_world.hpp)
    std::string surface;  // empty = "default"
    bool trigger = false; // overlaps are reported, nothing is blocked
    bool contactEvents = false;
    std::string enterEvent; // game event published when a body enters the trigger (the subject is
                            // the entering entity)
    std::string exitEvent;  // ... and when it leaves
};

// Task 9.2 (decision 068). A capsule character driven by the physics world's character controller.
// The entity's Transform position is the FEET; the player writes it back every tick (and the yaw of
// the camera rig into the rotation). `playerControlled`: the actions of the input map move it
// (Move, Jump, Crouch, Run); otherwise it stands still until something else drives it (enemies,
// Task 9.9).
struct CharacterController {
    float walkSpeed = 4.0f; // m/s
    float runSpeed = 6.5f;
    float crouchSpeed = 2.0f;
    float jumpHeight = 1.0f; // metres the feet rise
    float radius = 0.3f;
    float height = 1.8f;
    float crouchHeight = 1.0f;
    float stepHeight = 0.4f;
    float maxSlopeDegrees = 45.0f;
    bool playerControlled = false;
    // Decision 124. customMovement: the engine moves nothing; game code sets the full 3D velocity each tick
    // (game::moveCharacter) and owns gravity, jumping and air control. The three values below shape the
    // built-in player/NPC movement instead: m/s^2 the horizontal velocity approaches the wanted one on the
    // ground / in the air, and m/s^2 it is braked when nothing is wanted on the ground. 0 = instant (the old behaviour).
    bool customMovement = false;
    float groundAcceleration = 0.0f;
    float airAcceleration = 0.0f;
    float friction = 0.0f;
};

// Task 9.9 (decision 075). Next to a CharacterController that is not playerControlled: the
// NavRuntime walks it over the navmesh. The game writes `target` + `moveRequested` (or
// `stopRequested`); the system answers with `velocity` (m/s, horizontal, handed to the character by
// player_move), `state` (NavAgentState: 0 Idle, 1 Moving, 2 Arrived, 3 Unreachable, 4 Stuck, 5
// OffMesh) and `pathStatus` of the last request (NavPathStatus: 0 Found, 1 Partial, 2 StartOffMesh,
// 3 EndOffMesh, 4 Failed). `speed` scales the velocity, so it may change at any time.
struct NavAgent {
    float speed = 3.5f;
    glm::vec3 target{0.0f};
    bool moveRequested = false;
    bool stopRequested = false;
    glm::vec3 velocity{0.0f};
    int32_t state = 0;
    int32_t pathStatus = 0;
};

enum class PlayerCameraMode : uint8_t { FirstPerson, ThirdPerson };
// Next to a CameraComponent (named PlayerCamera: stok::CameraRig is the rig maths in core): the
// camera follows the first playerControlled CharacterController entity, else the first one (or the
// entity named `follow`) with mouse look. The player drives yaw and pitch from the Look action
// (cvars input.mouse_sensitivity, input.invert_y) and sets the CameraComponent's fovY from the cvar
// camera.fov; viewModelFovY is left alone. A scene with a PlayerCamera does not get the fly camera.
struct PlayerCamera {
    PlayerCameraMode mode = PlayerCameraMode::FirstPerson;
    std::string follow;     // entity name; empty = the first playerControlled CharacterController
    float armLength = 3.0f; // third person
    float shoulderOffset = 0.0f; // third person, metres to the right
};

// Task 9.4 (decision 070): next to a MeshRenderer whose model is skinned. The animation runtime
// plays the model's clips on its skeleton and hands the skin matrices to the render list.
// `controller` names a state machine file, project://anim/<controller>.json (parameters, layers,
// states, transitions, clip events; schema in stok/runtime/animation_runtime.hpp); without one the
// entity loops `clip` (empty = the model's first clip). `speed` multiplies the playback time (0
// pauses).
struct AnimatorComponent {
    std::string controller;
    std::string clip;
    float speed = 1.0f;
};

// Runtime only, not saved: what gameplay asked of the Animator since the last animation update (the
// facade's setAnimFloat / setAnimBool / triggerAnim write it, the animation runtime consumes it).
struct AnimatorInput {
    std::vector<std::pair<std::string, float>> values; // Bool parameters take 0 / 1
    std::vector<std::string> triggers;
};

// Runtime only, not saved (Task 13.3b, decision 131): the root motion of the entity's animator, written by the animation runtime.
// `delta` / `yaw` are of the last update (world space; read through game::rootMotionDelta). `pending` is what a CharacterController has
// not walked yet: PlayerRuntime::move turns it into a horizontal velocity and clears it. Without a controller the Transform moves directly.
struct RootMotion {
    glm::vec3 delta{0.0f};
    float yaw = 0.0f;
    glm::vec3 pending{0.0f};
};

// Inverse kinematics on an Animator's pose (Task 13.3c, decision 132). Joint names come from the model's skeleton. With `mid` set it is a
// two-bone chain root -> mid -> end (the end reaches `position`, the bend goes towards `pole` when usePole, else keeps its side); with `mid`
// empty it is a look-at: the joints from `root` down to `end` turn their `forward` axis to `position`. World space, `weight` 0..1.
struct IKTarget {
    std::string root;
    std::string mid;
    std::string end;
    glm::vec3 position{0.0f};
    glm::vec3 pole{0.0f};
    bool usePole = false;
    glm::vec3 forward{0.0f, 0.0f, 1.0f};
    float weight = 1.0f;
};

// Feet on the ground (Task 13.3c): a ray under each ankle (through the physics world) moves the pelvis to the lower foot and puts both feet on
// their ground. Needs the runtime's ground probe (the player sets it); without one the component does nothing.
struct FootIK {
    std::string pelvis;
    std::string leftHip, leftKnee, leftAnkle;
    std::string rightHip, rightKnee, rightAnkle;
    float weight = 1.0f;
    float rayUp = 0.5f;
    float maxDrop = 0.4f;
    float maxRaise = 0.4f;
    float smooth = 15.0f;
    bool alignFeet = true;
};

// Ragdoll of a skinned entity (Task 13.4, decision 133). Game code sets it through game::ragdoll / game::endRagdoll; the animation runtime
// builds the bodies from the skeleton, copies the simulated pose to the skin and writes `active`. `config` names
// project://ragdoll/<config>.ragdoll (limits and radii per joint; empty = automatic). Not saved with scenes.
struct Ragdoll {
    std::string config;
    bool requested = false;    // start on the next animation update
    bool endRequested = false; // blend back to the animation, then remove the bodies
    glm::vec3 impulse{0.0f};   // N*s given to the bodies at the start
    float drive = 0.0f;        // 0..1: 0 limp, more pulls the joints towards the animated pose
    float blendTime = 0.4f;    // seconds to blend back after endRagdoll
    bool active = false;       // runtime: bodies exist
    float blend = 0.0f;        // runtime: 1 = fully simulated, 0 = fully animated
};

// Runtime only, not saved: the skin matrices of the entity's pose (model * inverse bind, one per
// joint), written by the animation runtime in Presentation and read by the extraction. The vector
// is replaced by a new one only when the joint count changes, so draws may point into it.
struct SkinPose {
    std::shared_ptr<std::vector<glm::mat4>> matrices;
};

// Tags. Static: never moves by itself (its Transform is not watched for changes), it still follows
// a moving parent. TransformDirty: the local transform changed (or the entity is new); the next
// update recomputes this entity and its subtree.
struct Static {};
// Saved: the entity (and, through it, its subtree) is part of save games (runtime/save_game.hpp,
// Task 9.7).
struct Saved {};
struct TransformDirty {};

} // namespace stok
