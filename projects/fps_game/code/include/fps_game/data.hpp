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

// Describes the game's data structs to the engine ("fps_game.Tuning", "fps_game.SpawnWave", "fps_game.SpawnTable").
void registerData(stok::TypeRegistry &registry);

// What the HUD shows besides the health (Task 9.5): project://data/hud.json, "$type": "fps_game.HudText". The weapon (Task 9.8) takes the ammo over.
struct HudText {
    std::string objective = "Find the exit";
    std::string ammo = "-- / --";
};

} // namespace fps_game
