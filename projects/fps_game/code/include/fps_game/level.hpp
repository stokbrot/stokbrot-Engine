#pragma once

#include "stok/game/game_module.hpp"

namespace fps_game {

// The door and the alarm (Task 8.6): systems that use only the gameplay façade. Triggers fire events, "alarm.start" runs the steps of
// project://data/alarm.json, "door.open" opens the subject door, doors slide, movers walk.
void registerLevelSystems(stok::SystemRegistrar &systems);

} // namespace fps_game
