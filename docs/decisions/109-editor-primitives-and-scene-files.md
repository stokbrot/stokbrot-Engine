# 109: editor scene files, Play in Player, primitives

* Scene handling lives in `SceneFiles` (one place for dirty prompts); actions run after the frame is drawn because the panels hold the scene while the UI is built.
* Play in Player is a hidden-console child process (`stok_player.exe --project --scene`), its stdout goes to the Console log category `player`; one at a time.
* Cube/Plane are generated GLB files with fixed GUIDs under `assets/primitives/` of the project, cooked by the normal AutoCooker (no engine built-in mesh).
