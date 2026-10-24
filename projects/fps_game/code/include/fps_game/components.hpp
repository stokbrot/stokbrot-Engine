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

// Describes the game's components to the engine (scene files, the inspector): "fps_game.Health".
void registerComponents(stok::TypeRegistry &registry);

} // namespace fps_game
