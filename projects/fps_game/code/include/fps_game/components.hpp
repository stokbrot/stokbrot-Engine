#pragma once

#include "stok/scene/reflection.hpp"

#include <glm/glm.hpp>

#include <string>

namespace fps_game {

// Hit points of anything that can be damaged.
struct Health {
    float current = 100.0f;
    float max = 100.0f;
};

// A door that slides up when `open` is set (by the "door.open" event, the scene file or the inspector). The entity's Transform.y is
// closedY + progress, so the scene file places the closed door.
struct Door {
    bool open = false;
    float closedY = 0.0f;
    float openHeight = 3.0f; // meters
    float speed = 2.0f;      // meters per second
    float progress = 0.0f;   // meters opened now
};

// A sphere that fires `event` (once) when the entity named `watch` comes within `radius`. The subject of the event is the trigger.
struct Trigger {
    std::string watch = "player";
    float radius = 2.0f;
    std::string event = "alarm.start";
    bool fired = false;
};

// A button the player presses (Interact action, key E): while the entity named "player" is within `radius` the prompt text is shown; pressing
// Interact emits `event` with the entity named `target` as subject (the Door listens for "door.open"), plays `sound` and shows `message` in a
// popup for `seconds`. With `once` it works a single time. No code needed: add it in the editor (docs/TUTORIAL_DOOR.md).
struct Button {
    float radius = 2.0f;                  // meters
    std::string event = "door.open";
    std::string target = "door";          // name of the entity that receives the event
    std::string message = "Door opened";  // popup text after the press
    std::string prompt = "Press E to use"; // shown while the player is near
    float seconds = 2.5f;                 // how long the popup stays
    bool once = true;
    std::string sound = "door_motor";     // sound event played at the button ("" = none)
    int presses = 0;                      // how often it was used (filled in by the game)
};

// Moves its entity with a constant velocity (meters per second); a stand-in for a player or an enemy in scenario tests.
struct Mover {
    glm::vec3 velocity{0.0f};
};

// Casts a ray from its entity along `direction` (world space) every tick until it hits something, then stops: the hit is recorded here and `event`
// is emitted with the hit entity as subject. A scenario-test fixture for the raycast of the facade (and what a weapon will build on).
struct RayProbe {
    glm::vec3 direction{0.0f, -1.0f, 0.0f};
    float maxDistance = 10.0f;
    std::string event;
    bool done = false;
    std::string hitName;
    float hitDistance = -1.0f;
    std::string hitSurface;
};

// The player's weapon state (Task 9.8); the numbers of the gun are in project://data/weapon.json. Put it on the player entity (with Saved, ammo
// is part of a save game). Shots, recoil and reloads run in the "weapon" system from the Fire and Reload actions.
struct Weapon {
    bool initialized = false;   // false until the first tick fills the magazine and reserve from the data file
    int magazine = 0;           // rounds in the gun
    int reserve = 0;            // rounds carried
    float cooldown = 0.0f;      // seconds until the next shot may leave
    bool reloading = false;
    float reloadTimer = 0.0f;   // seconds of the reload left
    float kickPitch = 0.0f;     // camera kick still on the look (recovers by itself), radians
    float kickYaw = 0.0f;
    float hitMarker = 0.0f;     // seconds the hit marker stays up
    int shots = 0;              // statistics of this life
    int hits = 0;
    int kills = 0;
    uint32_t seed = 12345u;     // the spread and the sideways kick draw from it, so a run is repeatable
    glm::vec3 viewBase{0.0f};   // the view model's resting position, taken from its entity at the first tick
    bool viewBaseSet = false;
};

// Enemy AI (Task 9.9, decision 075). An enemy is an entity with Enemy, Health, CharacterController (not playerControlled), NavAgent and a Collider on
// the "flesh" surface; the numbers are in project://data/enemy.json. States: 0 Patrol, 1 Investigate, 2 Chase, 3 Attack, 4 Cover, 5 Dead.
struct Enemy {
    std::string route;           // Waypoint entities with this route name are walked in `order`
    std::string group;           // an ambush wave: the objective system wakes dormant enemies of a group (Task 9.10)
    bool dormant = false;        // waits where it stands, sees and hears nothing, until woken
    int state = 0;
    int waypoint = 0;            // index into the route's sorted waypoints
    float timer = 0.0f;          // waiting at a waypoint / searching / sitting in cover, seconds left
    float sinceSeen = 0.0f;      // seconds since the player was last seen (Chase)
    float fireCooldown = 0.0f;
    float repath = 0.0f;         // seconds until the chase target is refreshed
    bool hasLastKnown = false;
    glm::vec3 lastKnown{0.0f};   // where the player was last seen or heard
    bool issued = false;         // a move request for the current goal is out
    bool searching = false;      // Investigate / Cover: arrived, `timer` runs down
    glm::vec3 coverSpot{0.0f};   // where the enemy retreats to
    bool coverUsed = false;      // one retreat per life
    int heardShots = 0;          // the player's Weapon::shots last counted
    float lastHealth = -1.0f;
    bool sees = false;           // the player is in sight now (for tests and the inspector)
    int shots = 0;               // shots fired at the player
    int hits = 0;                // ... that hit
    uint32_t seed = 4242u;       // aim error draws from it
};

// A patrol stop: enemies with `route` equal to this walk to the waypoints of the route by `order` and wait `wait` seconds at each one.
struct Waypoint {
    std::string route;
    int order = 0;
    float wait = 0.0f;
};

// A place an enemy may retreat to when hurt: only one the player cannot see is used.
struct CoverPoint {
    int unused = 0;
};

// Describes the game's components to the engine (scene files, the inspector): "fps_game.Health".
void registerComponents(stok::TypeRegistry &registry);

} // namespace fps_game
