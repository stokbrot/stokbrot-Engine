#pragma once

#include "stok/game/game_module.hpp"

namespace fps_game {

// The door and the alarm (Task 8.6): systems that use only the gameplay façade. Triggers fire events, "alarm.start" runs the steps of
// project://data/alarm.json, "door.open" opens the subject door, doors slide, movers walk.
void registerLevelSystems(stok::SystemRegistrar &systems);

// The HUD (Task 9.5): shows project://ui/hud.rml and keeps its health bar, ammo and objective in step with the game state.
void registerHudSystems(stok::SystemRegistrar &systems);
void registerMenuSystems(stok::SystemRegistrar &systems); // Task 9.6
// The weapon (Task 9.8): hitscan from the camera, fire rate, spread, recoil, reload, damage to Health, view-model motion, impact feedback.
void registerWeaponSystems(stok::SystemRegistrar &systems);
void registerEnemySystems(stok::SystemRegistrar &systems); // Task 9.9
// The objective and the ambush (Task 9.10): progress "objective" (find_panel, survive, exit, done), the waves of data/spawn_table.json wake dormant
// enemies by group after "alarm.start", clearing them opens the exit and saves a checkpoint, "level.exit" ends the game.
void registerObjectiveSystems(stok::SystemRegistrar &systems);

} // namespace fps_game
