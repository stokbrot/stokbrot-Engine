#pragma once

#include "stok/scene/data_reflection.hpp"

#include <string>
#include <vector>

namespace fps_game {

// Numbers a designer changes without a build (project://data/tuning.json, "$type": "fps_game.Tuning"). Reloaded while the game runs.
struct Tuning {
    float playerSpeed = 6.0f;   // meters per second
    float jumpHeight = 1.1f;    // meters
    float maxHealth = 100.0f;
};

// One entry of a spawn table: which enemy, how many, and how long after the wave starts.
struct SpawnWave {
    std::string enemy = "grunt";
    int count = 1;
    float delay = 0.0f; // seconds
};

// project://data/spawn_table.json, "$type": "fps_game.SpawnTable".
struct SpawnTable {
    float interval = 5.0f; // seconds between waves
    std::vector<SpawnWave> waves;
};

// One step of the alarm: `at` seconds after "alarm.start", play `sound` at `target` and/or emit `event` with `target` as the subject.
struct AlarmStep {
    float at = 0.0f;
    std::string sound;           // empty = no sound
    std::string event;           // empty = no event
    std::string target = "door"; // name of an entity in the scene
};

// project://data/alarm.json, "$type": "fps_game.AlarmSequence".
struct AlarmSequence {
    std::vector<AlarmStep> steps;
};

// The objective line of the HUD for each step of the level (Task 9.10): project://data/objective.json, "$type": "fps_game.ObjectiveData".
struct ObjectiveData {
    std::string findPanel = "Find the control room";
    std::string survive = "Survive the ambush";
    std::string exit = "Reach the exit";
    std::string done = "Mission complete";
};

// Describes the game's data structs to the engine ("fps_game.Tuning", "fps_game.SpawnWave", "fps_game.SpawnTable").
void registerData(stok::TypeRegistry &registry);

// The weapon (Task 9.8): project://data/weapon.json, "$type": "fps_game.WeaponData". Reloaded while the game runs.
struct WeaponData {
    float damage = 25.0f;        // hit points per hit
    float fireRate = 8.0f;       // shots per second while the button is held
    int magazine = 12;           // rounds per magazine
    int reserve = 36;            // rounds carried besides the magazine at the start
    float reloadTime = 1.5f;     // seconds
    float range = 100.0f;        // meters
    float spread = 0.0f;         // half angle of the cone a shot may deviate in, radians
    float recoilPitch = 0.012f;  // camera kick up per shot, radians (times game.recoil_scale)
    float recoilYaw = 0.004f;    // camera kick sideways per shot, at most, radians
    float recoilRecovery = 0.15f; // radians per second the camera comes back to where it was aimed
};

// The enemies (Task 9.9): project://data/enemy.json, "$type": "fps_game.EnemyData". Reloaded while the game runs.
struct EnemyData {
    float patrolSpeed = 1.5f;     // m/s
    float chaseSpeed = 4.0f;
    float viewDistance = 25.0f;   // meters
    float viewHalfAngle = 0.9f;   // radians, the cone of a patrolling or searching enemy (an alerted one sees all around)
    float eyeHeight = 1.6f;
    float hearingRadius = 30.0f;  // a shot of the player within this distance alerts the enemy
    float loseSightTime = 4.0f;   // seconds of chasing a lost player before searching
    float searchTime = 3.0f;      // seconds spent looking around where the player was last known
    float attackRange = 15.0f;    // meters: closer than this and in sight, the enemy stands and shoots
    float fireRate = 2.0f;        // shots per second
    float damage = 8.0f;          // hit points per hit
    float aimError = 0.05f;       // half angle of the cone a shot may deviate in, radians
    float reactionTime = 0.3f;    // seconds between seeing the player and the first shot
    float coverBelow = 0.4f;      // health fraction under which the enemy retreats to cover once
    float coverTime = 3.0f;       // seconds in cover
    float turnRate = 6.0f;        // radians per second
    float repathInterval = 0.4f;  // seconds between refreshes of the chase target
    float corpseSeconds = 4.0f;   // a dead enemy is removed after this
};

// What the HUD shows besides the health (Task 9.5): project://data/hud.json, "$type": "fps_game.HudText". The weapon (Task 9.8) takes the ammo over.
struct HudText {
    std::string objective = "Find the exit";
    std::string ammo = "-- / --";
};

} // namespace fps_game
