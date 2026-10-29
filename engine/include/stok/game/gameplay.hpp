#pragma once

#include "stok/core/export.hpp"
#include "stok/game/data_store.hpp"
#include "stok/platform/input_actions.hpp"
#include "stok/scene/world.hpp"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The gameplay façade (Task 8.6, decision 065): free functions over handles, the only engine surface a game module (fps_game) uses besides
// reflection and the module API. It is also the list a scripting layer would bind later: nothing here needs a pointer, a template or an ECS type.
//
//   void onTrigger(stok::World &w) {
//       using namespace stok::game;
//       EntityId door = find(w, "door");
//       onEvent(w, "alarm.start", [&w](EntityId who) { playSound(w, "siren", position(w, who)); });
//       after(w, 2.0, [&w, door] { emit(w, "door.open", door); });
//       if (auto hit = raycast(w, position(w, door), {0, 0, 1}, 10.0f)) { destroy(w, hit->entity); }
//   }
//
// Handles are plain integers (EntityId, TimerId, HandlerId); a handle of a destroyed entity is simply "not alive" and every function accepts it.
// The services live in the world (attachGameplay), the engine glues physics and audio in through the two backend hooks, so this module needs
// neither. Time is simulation time: timers run in a PreSimulation system with the fixed tick, so a run with --fixed-dt is deterministic.
//
// Callbacks are code of the game module. They must not outlive it: the program calls Gameplay::clearCallbacks() before a module reload (timers,
// event handlers) and a module registers its handlers again when callbacksStale() says so. Main thread only.

namespace stok {
class Localization;
}

namespace stok::game {

using EntityId = uint32_t;
inline constexpr EntityId NO_ENTITY = 0xFFFFFFFFu;
using TimerId = uint32_t; // 0 = none
using HandlerId = uint32_t; // 0 = none

// A walking route over the navmesh (Task 9.9): `found` = the points lead to the target; otherwise they lead to the closest reachable spot (or are
// empty when start or end is off the mesh).
struct NavRoute {
    bool found = false;
    std::vector<glm::vec3> points;
    float length = 0.0f;
};

struct RayHit {
    EntityId entity = NO_ENTITY; // NO_ENTITY when the hit body has no entity
    glm::vec3 point{0.0f};
    glm::vec3 normal{0.0f, 1.0f, 0.0f};
    float distance = 0.0f;
    std::string surface; // the hit body's surface name ("default", "stone", ...), for footsteps and impacts
};

// Task 13.3d (decision 124): physics for game code. Game code never sees the physics types.
enum class GroundState : uint8_t { Air, Steep, Ground }; // Steep = touching ground that is too steep to stand on

struct CharacterInfo {
    GroundState ground = GroundState::Air;
    glm::vec3 groundNormal{0.0f, 1.0f, 0.0f};
    EntityId groundEntity = NO_ENTITY; // the entity under the feet (NO_ENTITY: none or no entity body)
    glm::vec3 velocity{0.0f};          // what the last step really achieved (never into the ground)
    glm::vec3 position{0.0f};          // the feet
    bool crouched = false;
    float height = 0.0f;
    bool grounded() const { return ground == GroundState::Ground; }
};

struct QueryHit {
    EntityId entity = NO_ENTITY;
    glm::vec3 point{0.0f};
    glm::vec3 normal{0.0f, 1.0f, 0.0f};
    float distance = 0.0f;
};

struct PhysicsQuery {
    uint32_t layerMask = 0xFFFFFFFFu; // bit n = physics layer n
    EntityId ignore = NO_ENTITY;      // that entity's body (or character) is skipped
};

struct PhysicsBackend {
    std::function<std::optional<CharacterInfo>(EntityId)> characterState;
    std::function<bool(EntityId, const glm::vec3 &)> moveCharacter; // full velocity for the next ticks (CharacterController::customMovement)
    std::function<bool(EntityId, const glm::vec3 &)> teleport;
    std::function<bool(EntityId, const glm::vec3 &)> setVelocity; // a rigid body, or a customMovement character
    std::function<std::optional<glm::vec3>(EntityId)> velocity;
    std::function<bool(EntityId, const glm::vec3 &)> addImpulse;
    std::function<bool(EntityId, const glm::vec3 &)> addForce;
    std::function<std::optional<QueryHit>(const glm::vec3 &, float, const glm::vec3 &, float, const PhysicsQuery &)> sphereCast;
    std::function<std::vector<EntityId>(const glm::vec3 &, float, const PhysicsQuery &)> overlapSphere;
    std::function<std::vector<EntityId>(const glm::vec3 &, const glm::vec3 &, const glm::quat &, const PhysicsQuery &)> overlapBox;
    std::function<std::vector<QueryHit>(const glm::vec3 &, const glm::vec3 &, float, const PhysicsQuery &)> raycastAll;
};

// Published on the world's EventBus by emit(), so engine code can listen too.
struct GameEvent {
    std::string name;
    EntityId subject = NO_ENTITY;
};

// The services behind the functions. Create one, give it the backends, attach it to the world. The program owns it.
class STOK_API Gameplay {
  public:
    using NavPathBackend = std::function<NavRoute(const glm::vec3 &from, const glm::vec3 &to)>;
    using RaycastBackend = std::function<std::optional<RayHit>(const glm::vec3 &origin, const glm::vec3 &direction, float maxDistance, EntityId ignore)>;
    using PrefabBackend = std::function<EntityId(std::string_view source, const glm::vec3 &position)>; // Task 13.5
    using SoundBackend = std::function<void(std::string_view name, const glm::vec3 &position)>;
    using LookBackend = std::function<glm::vec2()>; // (yaw, pitch) of the player camera, radians
    using LookKickBackend = std::function<void(float yaw, float pitch)>; // turns the player camera by a delta, radians (Task 9.8)
    // The game UI (Task 9.5): documents by name (project://ui/<name>.rml), elements by id.
    struct UiBackend {
        std::function<void(std::string_view document)> show;
        std::function<void(std::string_view document)> hide;
        std::function<void(std::string_view document, std::string_view element, std::string_view text)> setText;
        std::function<void(std::string_view document, std::string_view element, float fraction)> setValue;
    };

    // Menus and settings (Task 9.6): what the program offers a menu. Every function may be empty (headless without a window: the calls only count).
    struct SystemBackend {
        std::function<std::vector<std::string>()> uiEvents;            // clicks on data-event elements since the last call
        std::function<std::string(std::string_view name)> setting;     // a cvar's value as text, "" if there is none
        std::function<bool(std::string_view name, std::string_view value)> setSetting; // false: unknown cvar or refused value
        std::function<void()> saveSettings;                            // user://user.cfg and user://input.json
        std::function<void(bool open, bool pause)> setMenuOpen;        // menu input context on/off, pointer free, simulation paused
        std::function<void()> quit;
        std::function<void(std::string_view action)> beginRebind;      // the next key or mouse button binds to `action` (Escape cancels)
        std::function<bool()> rebinding;
        std::function<std::string(std::string_view action)> bindingName;
        std::function<void()> resetBindings;
        // Save games (Task 9.7): the program writes the Saved entities plus `progress`; a load replaces them and fills `progress`.
        std::function<bool(std::string_view slot, std::string_view level, const std::map<std::string, std::string> &progress)> saveGame;
        std::function<bool(std::string_view slot, std::map<std::string, std::string> *progress)> loadGame;
        std::function<bool(std::string_view slot)> hasSave;
        std::function<std::string(std::string_view slot)> saveLevel; // the level a slot was saved in ("" if unknown): loadGame switches to it first (decision 121)
    };

    explicit Gameplay(World &world);
    ~Gameplay();
    Gameplay(const Gameplay &) = delete;
    Gameplay &operator=(const Gameplay &) = delete;

    void setRaycastBackend(RaycastBackend backend) { raycast_ = std::move(backend); }
    World &world() const { return world_; }
    void setPhysicsBackend(PhysicsBackend backend) { physics_ = std::move(backend); }
    // The backend for the free physics functions; empty functions inside mean "not connected". Counts game.physics_calls.
    const PhysicsBackend &physicsBackend() const {
        ++physicsCalls_;
        return physics_;
    }
    void setNavPathBackend(NavPathBackend backend) { navPath_ = std::move(backend); }
    void setSoundBackend(SoundBackend backend) { sound_ = std::move(backend); }
    void setPrefabBackend(PrefabBackend backend) { prefab_ = std::move(backend); }
    EntityId spawnPrefab(std::string_view source, const glm::vec3 &position);
    void setLookBackend(LookBackend backend) { look_ = std::move(backend); }
    void setLookKickBackend(LookKickBackend backend) { lookKick_ = std::move(backend); }
    void kickLook(float yaw, float pitch) const {
        if (lookKick_) {
            lookKick_(yaw, pitch);
        }
    }
    void setUiBackend(UiBackend backend) { ui_ = std::move(backend); }
    // Task 13.8: the program lends its string tables; without them tr() returns the key.
    void setLocalization(Localization *localization) { localization_ = localization; }
    Localization *localization() const { return localization_; }
    void setSystemBackend(SystemBackend backend) { system_ = std::move(backend); }
    const SystemBackend &system() const { return system_; }
    void countSystemCall() { ++systemCalls_; }
    void countBehaviourHooks(int hooks) { behaviourHooks_ += hooks; }
    std::vector<uint32_t> &behaviourState(const void *key) { return behaviourState_[key]; }
    // The game's own saved state (Task 9.7): key/value text that goes into every save and comes back with a load.
    std::map<std::string, std::string> &progress() { return progress_; }
    // Levels (decision 121): a request made by game code, applied by the program after the frame (applyLevelRequest).
    struct LevelRequest {
        std::string path;     // project://... scene; empty = no request
        std::string thenLoad; // a save slot to load once the level is in
    };
    void requestLevel(std::string path, std::string thenLoad = {}) { request_ = {std::move(path), std::move(thenLoad)}; }
    LevelRequest takeLevelRequest() { return std::exchange(request_, {}); }
    const std::string &level() const { return level_; }
    void setLevel(std::string path) { level_ = std::move(path); }
    void countLevelLoad() { ++levelLoads_; }
    // The program's action state (Task 9.2); it must outlive the services or be reset to null first.
    void setActions(const ActionState *actions) { actions_ = actions; }
    const ActionState *actions() const { return actions_; }
    glm::vec2 lookAngles() const { return look_ ? look_() : glm::vec2(0.0f); }

    // Adds the "gameplay_timers" system (PreSimulation) that advances time and fires timers. Call once, before the first tick.
    bool registerSystems();

    // Drops every timer and event handler and bumps the epoch (module hot reload). Time keeps running.
    void clearCallbacks();

    // Timers and handlers are in the order they were made. A timer that fires may make or cancel timers.
    TimerId addTimer(double seconds, bool repeat, std::function<void()> callback);
    bool cancelTimer(TimerId id);
    HandlerId addHandler(std::string name, std::function<void(EntityId)> handler);
    bool removeHandler(HandlerId id);
    // Catch-all handler (decision 117): called for every event with its name and subject, after the handlers of that name. Cleared by clearCallbacks.
    using AnyHandler = std::function<void(std::string_view name, EntityId subject)>;
    HandlerId addAnyHandler(AnyHandler handler);
    void emit(const std::string &name, EntityId subject);

    void playSound(std::string_view name, const glm::vec3 &position);
    // Task 11.5 (decision 096): the decal pool. At most `limit` decals live; the next one reuses the oldest (the program sets the limit from
    // render.decals.max). Returns the entity (a reused one is moved, so a handle to an old decal may now point at the new one).
    EntityId spawnDecal(const glm::vec3 &position, const glm::vec3 &normal, float size);
    // Task 11.6 (decision 097): plays the particle effect `name` (project://particles/<name>.json) at `position`, pointing along `direction` (the effect's
    // local +Z; a surface normal for impact sparks, the barrel direction for a muzzle flash). The emitter entity is removed after `seconds` (the particles
    // already in flight keep flying); at most 128 effects are alive, the oldest goes first. An unknown name emits nothing (the renderer ignores it).
    EntityId spawnEffect(std::string_view name, const glm::vec3 &position, const glm::vec3 &direction, float seconds);
    void setDecalLimit(size_t limit) { decalLimit_ = std::max<size_t>(limit, 1); }
    size_t decalLimit() const { return decalLimit_; }
    void uiShow(std::string_view document);
    void uiHide(std::string_view document);
    void uiSetText(std::string_view document, std::string_view element, std::string_view text);
    void uiSetValue(std::string_view document, std::string_view element, float fraction);
    std::optional<RayHit> raycast(const glm::vec3 &origin, const glm::vec3 &direction, float maxDistance, EntityId ignore = NO_ENTITY) const;
    NavRoute navPath(const glm::vec3 &from, const glm::vec3 &to) const;

    double time() const { return time_; } // simulation seconds
    uint32_t epoch() const { return epoch_; }
    // Sounds requested so far, in order (the last 64 are kept), for tests and the stats run value "game.sounds".
    const std::vector<std::string> &soundLog() const { return soundLog_; }

    // game.timers, game.handlers, game.events_emitted, game.timers_fired, game.sounds, game.raycasts, game.decals (spawned so far), game.decals.live,
    // game.decals.reused, game.prefabs (spawnPrefab calls that made an entity), game.effects (spawned so far), game.effects.live; run value game.sound_log ("name@time,...").
    void publishStats(FrameStats &out) const;

  private:
    struct Timer {
        TimerId id = 0;
        double due = 0.0;
        double interval = 0.0;
        bool repeat = false;
        std::function<void()> callback;
    };
    struct Handler {
        HandlerId id = 0;
        std::string name;
        std::function<void(EntityId)> function;
    };
    void tick(double dt);

    World &world_;
    EventBus::Subscription subscription_;
    RaycastBackend raycast_;
    PhysicsBackend physics_;
    mutable int64_t physicsCalls_ = 0;
    NavPathBackend navPath_;
    SoundBackend sound_;
    PrefabBackend prefab_;
    int64_t prefabsSpawned_ = 0;
    LookBackend look_;
    LookKickBackend lookKick_;
    UiBackend ui_;
    Localization *localization_ = nullptr;
    SystemBackend system_;
    int64_t uiCalls_ = 0;
    int64_t systemCalls_ = 0;
    int64_t behaviourHooks_ = 0;
    std::map<const void *, std::vector<uint32_t>> behaviourState_;
    HandlerId nextAnyHandler_ = 1;
    std::map<std::string, std::string> progress_;
    LevelRequest request_;
    std::string level_;
    int64_t levelLoads_ = 0;
    const ActionState *actions_ = nullptr;
    std::vector<Timer> timers_;
    std::vector<Handler> handlers_;
    std::vector<std::pair<HandlerId, AnyHandler>> anyHandlers_;
    std::vector<std::string> soundLog_;
    std::deque<EntityId> decals_; // oldest first
    size_t decalLimit_ = 256;
    int64_t decalSerial_ = 0;
    int64_t decalsReused_ = 0;
    struct Effect {
        EntityId entity = NO_ENTITY;
        double until = 0.0;
    };
    std::deque<Effect> effects_; // oldest first
    int64_t effectSerial_ = 0;
    int64_t effectsExpired_ = 0;
    double time_ = 0.0;
    uint32_t epoch_ = 0;
    uint32_t nextTimer_ = 1;
    uint32_t nextHandler_ = 1;
    mutable int64_t raycasts_ = 0;
    mutable int64_t navPaths_ = 0;
    int64_t timersFired_ = 0;
    int64_t eventsEmitted_ = 0;
    int64_t sounds_ = 0;
};

STOK_API void attachGameplay(World &world, Gameplay *gameplay); // null detaches
STOK_API Gameplay *gameplay(World &world);                     // null if none attached; the functions below do nothing then

// Entities
STOK_API EntityId spawn(World &world, std::string_view name, const glm::vec3 &position);
STOK_API void destroy(World &world, EntityId entity);
STOK_API bool alive(World &world, EntityId entity);
STOK_API EntityId find(World &world, std::string_view name);  // first entity with that Name, NO_ENTITY if none
STOK_API std::string name(World &world, EntityId entity);     // "" if not alive or unnamed

// Transform (local position and rotation; the world matrix follows by itself)
STOK_API glm::vec3 position(World &world, EntityId entity);   // (0,0,0) if not alive
STOK_API void setPosition(World &world, EntityId entity, const glm::vec3 &position);
STOK_API glm::quat rotation(World &world, EntityId entity);
// Task 9.4: parameters of the entity's Animator (applied at its next animation update; an unknown name or a wrong type is a logged warning there)
STOK_API void setAnimFloat(World &world, EntityId entity, std::string_view parameter, float value);
STOK_API void setAnimBool(World &world, EntityId entity, std::string_view parameter, bool value);
STOK_API void triggerAnim(World &world, EntityId entity, std::string_view trigger);
STOK_API void setRotation(World &world, EntityId entity, const glm::quat &rotation);

// World queries and sounds (need the backends the program connected; without them: no hit, no sound, counted as nothing)
STOK_API std::optional<RayHit> raycast(World &world, const glm::vec3 &origin, const glm::vec3 &direction, float maxDistance,
                                       EntityId ignore = NO_ENTITY); // `ignore`: that entity's body is not hit (a shooter's own capsule)
STOK_API void playSound(World &world, std::string_view name, const glm::vec3 &position);
// Task 13.3d physics (decision 124). Run movement code in the fixed update (sim.tick_rate). Every call accepts a dead entity (false / nullopt / empty).
STOK_API std::optional<CharacterInfo> characterState(World &world, EntityId entity);
STOK_API bool moveCharacter(World &world, EntityId entity, const glm::vec3 &velocity); // CharacterController::customMovement only
STOK_API bool teleport(World &world, EntityId entity, const glm::vec3 &position);
// Task 13.3b (decision 131): the world-space move the entity's animation made in its last update (states with "rootMotion": true), 0 if none.
// A customMovement character is not moved by it: read this each frame and add it to your velocity (delta / dt).
STOK_API glm::vec3 rootMotionDelta(World &world, EntityId entity);
STOK_API float rootMotionYaw(World &world, EntityId entity); // radians turned about +Y in that update
STOK_API bool setVelocity(World &world, EntityId entity, const glm::vec3 &velocity);
// Task 13.4 (decision 133): ragdoll of a skinned entity (its Animator). ragdoll() starts at the next animation update: capsule bodies built from
// the skeleton fall from the current pose, `impulse` (N*s) is spread over them. Disable the entity's own character body yourself (a dead enemy
// should not keep colliding as a capsule). endRagdoll() blends back to the animation and removes the bodies. `drive` 0..1 pulls the joints
// towards the animated pose (0 = limp). `config` names project://ragdoll/<config>.ragdoll (per-joint limits and radii; empty = automatic).
STOK_API void ragdoll(World &world, EntityId entity, const glm::vec3 &impulse = glm::vec3(0.0f), std::string_view config = {});
STOK_API void endRagdoll(World &world, EntityId entity);
STOK_API void setRagdollDrive(World &world, EntityId entity, float drive);
STOK_API bool isRagdoll(World &world, EntityId entity); // its bodies exist (or a start is pending)
STOK_API std::optional<glm::vec3> velocity(World &world, EntityId entity);
STOK_API bool addImpulse(World &world, EntityId entity, const glm::vec3 &impulse); // N*s, dynamic RigidBody
STOK_API bool addForce(World &world, EntityId entity, const glm::vec3 &force);     // N for the next step
STOK_API std::optional<QueryHit> sphereCast(World &world, const glm::vec3 &origin, float radius, const glm::vec3 &direction, float maxDistance,
                                            const PhysicsQuery &query = {});
STOK_API std::vector<EntityId> overlapSphere(World &world, const glm::vec3 &center, float radius, const PhysicsQuery &query = {});
STOK_API std::vector<EntityId> overlapBox(World &world, const glm::vec3 &center, const glm::vec3 &halfExtents, const glm::quat &rotation = glm::quat(1, 0, 0, 0),
                                          const PhysicsQuery &query = {});
STOK_API std::vector<QueryHit> raycastAll(World &world, const glm::vec3 &origin, const glm::vec3 &direction, float maxDistance, const PhysicsQuery &query = {});
// Task 13.5: a new instance of a prefab file (made in the editor: Hierarchy > Create Prefab) at `position`, e.g. "project://assets/crate.prefab".
// NO_ENTITY (and a logged error) when the file cannot be read or is no prefab, or without gameplay services attached.
STOK_API EntityId spawnPrefab(World &world, std::string_view source, const glm::vec3 &position);
// Task 11.5: sticks a decal (the built-in bullet hole, `size` metres wide) on a surface: `normal` is the surface normal at `position` (RayHit::point and
// ::normal). At most render.decals.max decals live, the oldest is reused. NO_ENTITY without gameplay services attached.
STOK_API EntityId spawnDecal(World &world, const glm::vec3 &position, const glm::vec3 &normal, float size = 0.25f);
// Task 11.6: plays a particle effect (a muzzle flash, impact sparks) from project://particles/<name>.json at `position`, pointing along `direction`.
// `seconds` is how long the emitter exists (a burst-only effect needs a moment, a continuous one stops when it is gone); the particles already
// flying finish. NO_ENTITY without gameplay services attached.
STOK_API EntityId spawnEffect(World &world, std::string_view name, const glm::vec3 &position, const glm::vec3 &direction, float seconds = 0.2f);

// Navigation (Task 9.9, decision 075): the entity needs a CharacterController (not playerControlled) and a NavAgent. navMoveTo starts the walk on
// the next tick (`speed` < 0 keeps the agent's), navStop ends it; the agent's NavAgent.state / pathStatus say how it goes. navPath asks for a
// route now (needs the program's navigation backend; empty and not found without it).
STOK_API void navMoveTo(World &world, EntityId entity, const glm::vec3 &target, float speed = -1.0f);
STOK_API void navStop(World &world, EntityId entity);
STOK_API NavRoute navPath(World &world, const glm::vec3 &from, const glm::vec3 &to);

// The game UI (Task 9.5, decision 071): a document is project://ui/<name>.rml, an element is found by its id. uiSetText replaces the element's
// text, uiSetValue (0..1) sets its width to that share of its parent (health bars). Values are remembered, so they may be set before the
// document is shown and survive a hot reload. Without a UI backend (headless without renderer) the calls only count.
STOK_API void uiShow(World &world, std::string_view document);
STOK_API void uiHide(World &world, std::string_view document);
STOK_API void uiSetText(World &world, std::string_view document, std::string_view element, std::string_view text);
STOK_API void uiSetValue(World &world, std::string_view document, std::string_view element, float fraction);

// Localization (Task 13.8, decision 127): the text for `key` in the language of the cvar game.language ({0}, {1} ... are replaced by `args`).
// trPlural picks key.one for 1 and key.other otherwise, {0} is the count. A key without text is logged once and returned as it is, so does
// a program without string tables.
STOK_API std::string tr(World &world, std::string_view key, const std::vector<std::string> &args = {});
STOK_API std::string trPlural(World &world, std::string_view key, int64_t count, const std::vector<std::string> &args = {});

// Menus and settings (Task 9.6, decision 072). uiEvents drains the clicks on elements with a data-event="name" attribute. A setting is a cvar by
// name, as text ("0.003", "true", "borderless"); setSetting is false for an unknown cvar or a value its validator refuses. saveSettings writes the
// saved cvars to user://user.cfg and the key bindings to user://input.json. setMenuOpen(true, pause) switches to the menu input context (gameplay
// actions read as released), frees the pointer and, with pause, stops the fixed ticks (Presentation systems keep running, so a menu belongs there).
// beginRebind(action): the next key or mouse button the player presses becomes the primary binding of that button action; Escape cancels.
// Without a backend the functions do nothing and read as empty.
STOK_API std::vector<std::string> uiEvents(World &world);
STOK_API std::string setting(World &world, std::string_view name);
STOK_API bool setSetting(World &world, std::string_view name, std::string_view value);
STOK_API void saveSettings(World &world);
STOK_API void setMenuOpen(World &world, bool open, bool pause = true);
STOK_API void quitGame(World &world);
STOK_API void beginRebind(World &world, std::string_view action);
STOK_API bool rebinding(World &world);
STOK_API std::string bindingName(World &world, std::string_view action); // "Space", "Mouse Left"
STOK_API void resetBindings(World &world);

// Save games (Task 9.7, decision 073). saveGame writes user://saves/<slot>.save: the entities that carry the Saved tag with their components
// plus the progress values. loadGame replaces those entities and the progress (all or nothing: false and nothing changes for a missing, corrupt
// or too new file) and emits "game.loaded" on success. Progress is the game's own key/value text, kept for the whole run.
STOK_API bool saveGame(World &world, std::string_view slot);
STOK_API bool loadGame(World &world, std::string_view slot);
STOK_API bool hasSave(World &world, std::string_view slot);

// Levels (decision 121). loadLevel("scenes/level2.scene") or loadLevel("project://scenes/level2.scene") asks for another scene; nothing happens
// at the call, the program applies it after the frame (applyLevelRequest): every entity is destroyed, the scene is loaded, behaviours start on the
// new entities and "level.loaded" is emitted. Timers, event handlers and progress carry over. A save remembers its level: loadGame switches to it
// first (and finishes after the switch). currentLevel is "" until the program has loaded a scene.
STOK_API void loadLevel(World &world, std::string_view path);
STOK_API std::string currentLevel(World &world);
// Program side. The scene the program has just loaded by itself (start scene, --scene).
STOK_API void setCurrentLevel(World &world, std::string_view path);
struct LevelLoader {
    std::function<bool(const std::string &path)> exists; // a level that is missing is refused before anything is destroyed
    std::function<bool(const std::string &path)> load;   // loads the scene into the (now empty) world and does the program's own follow-up
};
// Applies a pending request: true if a level was loaded. Call it between frames, never from inside a system.
STOK_API bool applyLevelRequest(World &world, const LevelLoader &loader);
STOK_API void setProgress(World &world, std::string_view key, std::string_view value);
STOK_API std::string progress(World &world, std::string_view key); // "" if never set

// Input actions (Task 9.2): by name, as of the current frame (the input map's contexts decide what is active). Unknown names and a world
// without actions read as released and zero. A press edge is seen for exactly one frame.
STOK_API bool actionDown(World &world, std::string_view action);
STOK_API bool actionPressed(World &world, std::string_view action);
STOK_API bool actionReleased(World &world, std::string_view action);
STOK_API float actionAxis(World &world, std::string_view action);       // axis1d (and the x of an axis2d)
STOK_API glm::vec2 actionAxis2(World &world, std::string_view action);  // axis2d
STOK_API glm::vec2 lookAngles(World &world);                            // (yaw, pitch) of the player camera, radians (yaw turns left, pitch looks up)
STOK_API void kickLook(World &world, float yaw, float pitch);           // turns the player camera by a delta (weapon recoil); nothing without a player camera

// Events (names are free text, "door.open"); handlers get the subject of the event
STOK_API HandlerId onEvent(World &world, const std::string &name, std::function<void(EntityId)> handler);
STOK_API void offEvent(World &world, HandlerId id);
STOK_API HandlerId onAnyEvent(World &world, std::function<void(std::string_view name, EntityId subject)> handler); // every event, any name (decision 117)
STOK_API std::vector<uint32_t> &behaviourState(World &world, const void *key); // per-world scratch of the behaviour systems (start flags); emptied with the callbacks on a reload
STOK_API void countBehaviourHooks(World &world, int hooks); // stats game.behaviour_hooks: called by the systems STOK_COMPONENT adds (stok/game.hpp)
STOK_API void emit(World &world, const std::string &name, EntityId subject = NO_ENTITY);

// Timers (simulation seconds)
STOK_API TimerId after(World &world, double seconds, std::function<void()> callback);
STOK_API TimerId every(World &world, double seconds, std::function<void()> callback);
STOK_API void cancel(World &world, TimerId id);
STOK_API double time(World &world);

// Data files (Task 8.5): the object of project://data/<name>.json if it is loaded and its struct is T. Do not keep the pointer across frames.
template <class T>
const T *data(World &world, std::string_view name) {
    const DataStore *store = dataStore(world);
    return store ? store->get<T>(name) : nullptr;
}

// True once per callback reset: a module keeps `uint32_t seen = UINT32_MAX;` and registers its handlers when this returns true (first run and
// after every module reload).
STOK_API bool callbacksStale(World &world, uint32_t &seen);

} // namespace stok::game
