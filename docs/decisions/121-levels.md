# 121 Switching levels

Status: accepted (Task H4)

- `game::loadLevel(world, "scenes/level2.scene")` only stores a request. The program applies it between frames (`game::applyLevelRequest`), so no system runs while entities are destroyed: all entities go, the scene loads, behaviours start on the new entities (their start flags are per entity), `level.loaded` is emitted.
- Timers, event handlers and `progress` live in `Gameplay`, so they carry over; a level that does not exist is refused before anything is destroyed.
- A save stores the level (`SaveData.level` is now the scene path, not the project name). `loadGame` from another level requests that level first and finishes the load after the switch; saves from older versions (a project name there) load in place as before.
- The player and the editor's Play both apply it (the editor loads through its own `load`; Stop restores the edited scene). Stats `game.level_loads`, run value `game.level`, Tracy zone `Game.LoadLevel`.
