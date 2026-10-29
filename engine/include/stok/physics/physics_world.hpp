#pragma once

#include "stok/core/camera_rig.hpp"
#include "stok/core/debug_draw.hpp"
#include "stok/core/export.hpp"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The physics world (Task 7.3, decision 048): Jolt behind a small interface, no Jolt type is visible here. Depends on `core` only.
//
// Units: metres, kilograms, seconds, right-handed, Y up (gravity is (0, -9.81, 0)). A body is a rigid shape in one collision LAYER.
//
// Layers: a world has up to 16 named layers (PhysicsConfig::layers). Which layers collide is a symmetric matrix built from
// PhysicsLayerDesc::collidesWith (naming the pair on either side is enough). A layer is either static (only static bodies live in it)
// or moving (dynamic and kinematic bodies); that split is Jolt's broad phase layer. The default layers are
//   static (static)  collides with dynamic, character
//   dynamic          collides with static, dynamic, character, trigger
//   character        collides with static, dynamic, character, trigger
//   trigger          collides with dynamic, character
//
// Surfaces (Task 7.4): every body has a surface type, a name from PhysicsConfig::surfaces ("default" first, at most 255), which queries
// report so that footsteps, impacts and decals can pick the right sound and effect. Queries (raycast, raycastAll, sphereCast,
// overlapSphere, overlapBox) see the world as of the last step() and the last setPosition/setRotation, and take a PhysicsQueryFilter.
//
// Triggers and contact events (Task 7.5): a body with `sensor` set is a trigger volume (Static or Kinematic): it is overlapped but never pushes
// or blocks anything. step() collects Begin / End events per body pair (several touching shapes count once), readable with contactEvents()
// until the next step. A sensor reports every body its layer collides with; a solid pair reports only if one of the two has `contactEvents`.
// Sensors detect moving bodies only (not Static ones). A solid contact ends when either body falls asleep and begins again when it wakes.
//
// Characters (Task 7.6): a kinematic capsule controller (Jolt CharacterVirtual) that you drive with updateCharacter(id, input, dt) once per
// tick, before or after step(). It slides along walls, refuses slopes steeper than maxSlopeDegrees, climbs steps up to stepHeight, sticks to the
// floor going downhill, jumps exactly jumpHeight metres (with gravity of the world) and crouches (it can only stand up again where there is room).
// It owns an inner body (characterBody) so sensors and queries see it; do not destroy or move that body yourself.
//
// Stepping: step(dt) advances by exactly dt seconds, on the calling thread (one job system thread, so a run is reproducible on one
// machine and build: the same bodies and the same sequence of calls give bit-identical results). Call it with the fixed tick.
// Not thread-safe. Bodies are referred to by PhysicsBodyId; a destroyed id is refused by every call (no crash) and ids are not reused
// until their slot's sequence number wraps.

namespace stok {

class FrameStats;

inline constexpr size_t MAX_PHYSICS_LAYERS = 16;

struct PhysicsLayerDesc {
    std::string name;
    bool isStatic = false;
    std::vector<std::string> collidesWith;
};

struct PhysicsConfig {
    uint32_t maxBodies = 65536;
    glm::vec3 gravity{0.0f, -9.81f, 0.0f};
    std::vector<PhysicsLayerDesc> layers; // empty = the default layers (see above)
    std::vector<std::string> surfaces;    // empty = {"default"}; the first one is what a body without a surface gets
    int collisionSteps = 1;               // Jolt collision steps per step() call (raise it when dt is large)
    uint32_t maxBodyPairs = 65536;
    uint32_t maxContactConstraints = 20480;
    size_t tempAllocatorBytes = 16u * 1024u * 1024u;
};

enum class PhysicsShapeKind : uint8_t { Box, Sphere, Capsule };

// A box has halfExtents; a sphere a radius; a capsule a radius and the half height of its straight part along local Y (total height
// is 2 * (halfHeight + radius)). Sizes must be finite and > 0 (a capsule halfHeight may be 0).
struct PhysicsShapeDesc {
    PhysicsShapeKind kind = PhysicsShapeKind::Box;
    glm::vec3 halfExtents{0.5f};
    float radius = 0.5f;
    float halfHeight = 0.5f;

    static PhysicsShapeDesc box(const glm::vec3 &half) { return {PhysicsShapeKind::Box, half, 0.5f, 0.5f}; }
    static PhysicsShapeDesc sphere(float radius) { return {PhysicsShapeKind::Sphere, glm::vec3(0.5f), radius, 0.5f}; }
    static PhysicsShapeDesc capsule(float radius, float halfHeight) { return {PhysicsShapeKind::Capsule, glm::vec3(0.5f), radius, halfHeight}; }
};

// Static: never moves. Kinematic: moved by the game (moveKinematic / velocity), pushes dynamic bodies, is not pushed.
enum class PhysicsBodyType : uint8_t { Static, Kinematic, Dynamic };

struct PhysicsBodyDesc {
    PhysicsShapeDesc shape;
    PhysicsBodyType type = PhysicsBodyType::Dynamic;
    std::string layer; // empty = "static" for static bodies, "dynamic" for the others
    glm::vec3 position{0.0f};
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
    glm::vec3 linearVelocity{0.0f};
    float mass = 0.0f;           // kg; 0 = from the volume at 1000 kg/m^3
    float friction = 0.5f;
    float restitution = 0.0f;
    float linearDamping = 0.0f;
    float angularDamping = 0.05f;
    float gravityFactor = 1.0f;
    bool allowSleeping = true;
    std::string surface;         // empty = the first surface of the world
    bool sensor = false;         // a trigger volume: Static or Kinematic only; detects overlaps, causes no collision response
    bool contactEvents = false;  // report solid contacts of this body (sensors always report)
    uint64_t userData = 0;       // yours, returned by userData(id)
};

struct PhysicsBodyId {
    uint32_t value = 0xFFFFFFFFu;
    bool valid() const { return value != 0xFFFFFFFFu; }
    friend bool operator==(PhysicsBodyId a, PhysicsBodyId b) { return a.value == b.value; }
};

// Which bodies a query may hit: layers whose bit is set in layerMask (bit n = layer n; PhysicsWorld::layerMask builds one from names),
// and not the body `ignore` (the shooter's own body, for instance).
struct PhysicsQueryFilter {
    uint32_t layerMask = 0xFFFFFFFFu;
    PhysicsBodyId ignore;
};

struct PhysicsHit {
    PhysicsBodyId body;
    glm::vec3 position{0.0f}; // where the ray / the shape's surface touched the body
    glm::vec3 normal{0.0f};   // of the body's surface at the hit, pointing towards the query (unit length)
    float distance = 0.0f;    // from the origin along the direction (for a sphere cast: how far the centre travelled)
    uint32_t surface = 0;     // index into the world's surfaces; PhysicsWorld::surfaceName
    uint64_t userData = 0;    // of the body
};

struct PhysicsCharacterId {
    uint32_t value = 0xFFFFFFFFu;
    bool valid() const { return value != 0xFFFFFFFFu; }
    friend bool operator==(PhysicsCharacterId a, PhysicsCharacterId b) { return a.value == b.value; }
};

struct PhysicsCharacterDesc {
    glm::vec3 position{0.0f};  // the feet
    float radius = 0.3f;
    float height = 1.8f;       // standing, feet to top of head (> 2 * radius)
    float crouchHeight = 1.0f; // (> 2 * radius, <= height)
    float maxSlopeDegrees = 45.0f;
    float stepHeight = 0.4f;
    float jumpHeight = 1.0f;   // metres the feet rise on a jump (0 = cannot jump)
    float mass = 70.0f;
    std::string layer;         // empty = "character"; must be a moving layer
    bool contactEvents = false; // report solid contacts of the inner body too (sensors always see it)
    uint64_t userData = 0;
};

struct PhysicsCharacterInput {
    glm::vec3 velocity{0.0f}; // wanted horizontal velocity in m/s (y is ignored); applied fully, also in the air
    bool jump = false;        // honoured while standing on walkable ground
    bool crouch = false;      // held
    // Custom movement (decision 124): `velocity` is the complete 3D velocity in m/s for this step; the world adds no gravity and ignores `jump`.
    // The caller owns gravity, jumping, friction and air control. Collision, step-up and sliding still happen; sticking to the floor
    // only applies while the velocity does not point upward.
    bool fullVelocity = false;
};

enum class PhysicsGround : uint8_t { Air, Steep, Ground };

struct PhysicsCharacterState {
    glm::vec3 position{0.0f}; // the feet
    glm::vec3 velocity{0.0f};                  // while grounded it never points into the ground
    PhysicsGround ground = PhysicsGround::Air; // Steep = touching ground that is too steep to stand on
    glm::vec3 groundNormal{0.0f, 1.0f, 0.0f};
    PhysicsBodyId groundBody;                  // invalid in the air
    uint32_t groundSurface = 0;                // surface of groundBody
    bool crouched = false;
    float height = 0.0f;                       // current, standing or crouching
    bool grounded() const { return ground == PhysicsGround::Ground; }
};

enum class PhysicsContactKind : uint8_t { Begin, End };

// One body pair starting or stopping to touch. For a sensor pair `a` is the sensor; otherwise `a` is the body with the lower id.
// position / normal (from a towards b) are set on Begin only.
struct PhysicsContactEvent {
    PhysicsContactKind kind = PhysicsContactKind::Begin;
    bool sensor = false;
    PhysicsBodyId a;
    PhysicsBodyId b;
    uint64_t userDataA = 0; // as given at creation, kept on End even if the body is gone by then
    uint64_t userDataB = 0;
    glm::vec3 position{0.0f};
    glm::vec3 normal{0.0f};
};

// ---- ragdolls (Task 13.4, decision 133)
// A ragdoll is a tree of capsule bodies joined by swing-twist constraints. The caller lists the bodies parents first (parent < own index,
// exactly one root with parent -1); every position and rotation is in world space at creation (the pose the ragdoll starts in). A capsule's
// local Y runs along its bone. The constraint of a non-root body sits at `joint`, its twist axis is the body's Y axis.
struct PhysicsRagdollId {
    uint32_t value = 0xFFFFFFFFu;
    bool valid() const { return value != 0xFFFFFFFFu; }
    friend bool operator==(PhysicsRagdollId a, PhysicsRagdollId b) { return a.value == b.value; }
};

struct PhysicsRagdollBody {
    int32_t parent = -1;
    glm::vec3 position{0.0f}; // capsule centre
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
    float radius = 0.05f;
    float halfHeight = 0.1f; // of the straight part
    float mass = 0.0f;       // kg; 0 = from the volume at 1000 kg/m^3
    glm::vec3 joint{0.0f};   // world position of the joint to the parent
    float swingDegrees = 45.0f;     // half cone angle, 0..180
    float twistMinDegrees = -30.0f; // -180..max
    float twistMaxDegrees = 30.0f;  // min..180
};

struct PhysicsRagdollDesc {
    std::vector<PhysicsRagdollBody> bodies;
    std::string layer; // empty = "dynamic"
    uint64_t userData = 0;
    float friction = 0.6f;
    float jointFriction = 0.5f; // N m of resistance in every joint
    float driveTorque = 120.0f; // N m a joint motor may apply at driveRagdoll strength 1
};

struct PhysicsStats {
    int64_t bodies = 0;        // alive now
    int64_t activeBodies = 0;  // awake now
    int64_t steps = 0;         // step() calls
    int64_t bodiesCreated = 0;
    int64_t bodiesDestroyed = 0;
    int64_t updateErrors = 0;  // steps that ran out of contact or body pair memory
    int64_t queries = 0;       // raycast / sphereCast / overlap calls with valid input
    int64_t queryHits = 0;     // hits returned by them
    int64_t contactBegins = 0; // events reported so far
    int64_t contactEnds = 0;
    int64_t lastStepEvents = 0;
    int64_t characters = 0;       // alive now
    int64_t characterUpdates = 0; // updateCharacter calls that ran
    int64_t ragdolls = 0;         // alive now
    int64_t ragdollBodies = 0;    // their bodies
    int64_t ragdollsCreated = 0;
    double lastStepMs = 0.0;
    double totalStepMs = 0.0;
};

class STOK_API PhysicsWorld {
  public:
    // nullptr and a message for an unknown layer name, more than 16 layers, a duplicate layer name or a Jolt setup failure.
    static std::unique_ptr<PhysicsWorld> create(const PhysicsConfig &config, std::string *error);
    ~PhysicsWorld();
    PhysicsWorld(const PhysicsWorld &) = delete;
    PhysicsWorld &operator=(const PhysicsWorld &) = delete;

    // ---- bodies
    // Invalid id and a message for a bad size or mass, an unknown layer, a static body in a moving layer (or the reverse), or a full world.
    PhysicsBodyId createBody(const PhysicsBodyDesc &desc, std::string *error);
    bool destroyBody(PhysicsBodyId id); // false for a stale or invalid id
    bool alive(PhysicsBodyId id) const;

    // ---- stepping
    // Advances the simulation by dt seconds (finite, > 0, at most 0.25). Returns false (and does nothing) for a bad dt.
    bool step(float dt);
    void setGravity(const glm::vec3 &gravity);
    glm::vec3 gravity() const;

    // ---- reading a body (a stale id reads as zero / the identity and false)
    glm::vec3 position(PhysicsBodyId id) const;
    glm::quat rotation(PhysicsBodyId id) const;
    glm::vec3 linearVelocity(PhysicsBodyId id) const;
    glm::vec3 angularVelocity(PhysicsBodyId id) const;
    bool awake(PhysicsBodyId id) const; // false for a body that went to sleep (and for static bodies)
    std::optional<PhysicsBodyType> bodyType(PhysicsBodyId id) const;
    std::string layerName(PhysicsBodyId id) const;
    uint64_t userData(PhysicsBodyId id) const;

    // ---- changing a body (all return false for a stale id; they wake the body)
    bool setPosition(PhysicsBodyId id, const glm::vec3 &position);
    bool setRotation(PhysicsBodyId id, const glm::quat &rotation);
    bool setLinearVelocity(PhysicsBodyId id, const glm::vec3 &velocity);
    bool setAngularVelocity(PhysicsBodyId id, const glm::vec3 &velocity);
    bool addImpulse(PhysicsBodyId id, const glm::vec3 &impulse);   // N*s at the centre of mass (dynamic bodies only)
    bool addForce(PhysicsBodyId id, const glm::vec3 &force);       // N for the next step (dynamic bodies only)
    // Moves a kinematic body to the target over dt seconds so that it pushes what is in the way (sets its velocity); false for other types.
    bool moveKinematic(PhysicsBodyId id, const glm::vec3 &targetPosition, const glm::quat &targetRotation, float dt);
    bool setLayer(PhysicsBodyId id, std::string_view layer); // false for an unknown layer or a static/moving mismatch

    // ---- characters
    // nullopt-like invalid id and a message for a bad desc (non-finite numbers, height <= 2 * radius, crouchHeight out of range, unknown or static layer).
    PhysicsCharacterId createCharacter(const PhysicsCharacterDesc &desc, std::string *error = nullptr);
    bool destroyCharacter(PhysicsCharacterId id);
    bool characterAlive(PhysicsCharacterId id) const;
    // One tick of movement (0 < dt <= 0.25, finite input); false for a stale id or bad input.
    bool updateCharacter(PhysicsCharacterId id, const PhysicsCharacterInput &input, float dt);
    std::optional<PhysicsCharacterState> characterState(PhysicsCharacterId id) const;
    PhysicsBodyId characterBody(PhysicsCharacterId id) const; // invalid for a stale id
    bool teleportCharacter(PhysicsCharacterId id, const glm::vec3 &feetPosition); // also stops it

    // ---- ragdolls
    // Invalid id and a message for an empty or malformed desc (bad parent order, non-finite numbers, limits out of range, unknown or static layer).
    // The ragdoll starts awake and limp. Its bodies are ordinary dynamic bodies for queries and contact events but are owned by the ragdoll
    // (destroyBody refuses them; destroyRagdoll removes them).
    PhysicsRagdollId createRagdoll(const PhysicsRagdollDesc &desc, std::string *error = nullptr);
    bool destroyRagdoll(PhysicsRagdollId id);
    bool ragdollAlive(PhysicsRagdollId id) const;
    std::vector<PhysicsBodyId> ragdollBodies(PhysicsRagdollId id) const; // in desc order; empty for a stale id
    bool addRagdollImpulse(PhysicsRagdollId id, const glm::vec3 &impulse); // N*s spread over all bodies
    bool setRagdollVelocity(PhysicsRagdollId id, const glm::vec3 &velocity);
    // Powers the joints towards `targetRotations` (one world rotation per body, the pose each capsule should have). strength 0..1 scales the
    // motor torque; 0 switches the motors off (limp). A size mismatch or a stale id returns false.
    bool driveRagdoll(PhysicsRagdollId id, float strength, std::span<const glm::quat> targetRotations);

    // ---- contact events
    // Begin / End events of the last step(), sorted by (a, b). A body destroyed while touching reports its End in the next step.
    std::span<const PhysicsContactEvent> contactEvents() const;
    // The bodies currently touching `id` (those with a reported pair; for a sensor: what is inside it).
    std::vector<PhysicsBodyId> touching(PhysicsBodyId id) const;

    // ---- queries (valid input: finite numbers, a non-zero direction, maxDistance > 0, radius > 0; otherwise nothing is hit)
    // The closest body hit by the ray from origin along direction (any length) within maxDistance. A body the ray starts inside is not hit
    // by its inside faces, so shoot from outside or ignore the shooter.
    std::optional<PhysicsHit> raycast(const glm::vec3 &origin, const glm::vec3 &direction, float maxDistance, const PhysicsQueryFilter &filter = {}) const;
    // Every body the ray crosses (the first hit of each), closest first, at most maxHits.
    std::vector<PhysicsHit> raycastAll(const glm::vec3 &origin, const glm::vec3 &direction, float maxDistance, const PhysicsQueryFilter &filter = {}, size_t maxHits = 32) const;
    // Sweeps a sphere of `radius` from origin along direction; the closest body it touches.
    std::optional<PhysicsHit> sphereCast(const glm::vec3 &origin, float radius, const glm::vec3 &direction, float maxDistance, const PhysicsQueryFilter &filter = {}) const;
    // The bodies that overlap the sphere / the box, each once, in no particular order.
    std::vector<PhysicsBodyId> overlapSphere(const glm::vec3 &center, float radius, const PhysicsQueryFilter &filter = {}) const;
    std::vector<PhysicsBodyId> overlapBox(const glm::vec3 &center, const glm::vec3 &halfExtents, const glm::quat &rotation, const PhysicsQueryFilter &filter = {}) const;
    // A CameraProbe (Task 7.7) for the spring arm of a CameraRig: sweeps a sphere with sphereCast. Leave the followed character's body out with
    // filter.ignore and triggers out with the layer mask. The probe refers to this world: do not use it after the world is gone.
    CameraProbe cameraProbe(const PhysicsQueryFilter &filter = {}) const;
    // A layer mask for the given layer names; nullopt if one of them is unknown.
    std::optional<uint32_t> layerMask(const std::vector<std::string> &names) const;

    // ---- surfaces
    int surfaceCount() const;
    std::optional<uint32_t> surfaceIndex(std::string_view name) const;
    std::string surfaceName(uint32_t index) const; // empty for an index out of range
    uint32_t surface(PhysicsBodyId id) const;      // 0 for a stale id
    bool setSurface(PhysicsBodyId id, std::string_view name); // false for a stale id or an unknown surface

    // ---- layers
    int layerCount() const;
    std::optional<int> layerIndex(std::string_view name) const;
    bool layersCollide(std::string_view a, std::string_view b) const; // false for unknown names

    // ---- observability
    PhysicsStats stats() const;
    // Sets physics.bodies, physics.activeBodies, physics.steps, physics.bodiesCreated, physics.bodiesDestroyed, physics.updateErrors,
    // physics.queries, physics.queryHits, physics.contactBegins, physics.contactEnds, physics.contactEvents, physics.touchingPairs, physics.characters, physics.characterUpdates, physics.ragdolls, physics.ragdoll_bodies,
    // physics.stepMicros (last), physics.totalStepMillis.
    void reportStats(FrameStats &stats) const;
    // Outlines of every body: static grey, awake dynamic green, sleeping dynamic blue, kinematic yellow.
    void debugDraw(DebugDraw &draw, DebugDepth depth) const;

  private:
    PhysicsWorld();
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace stok
