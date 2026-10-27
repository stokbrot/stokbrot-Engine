# 108 Shared gameplay glue for the player and the editor's Play

Status: accepted (editor round 2, written down afterwards)

- `stok/runtime/gameplay_glue.hpp` is the one place that connects the gameplay façade to physics, navigation, the player character and audio (`gameplayPhysicsConfig`, `connectGameplay`, `forwardPhysicsTriggers`). The player and the editor's Play both call it, so a game component (fps_game's `Button`, a weapon) behaves the same in both.
- For this, `runtime` may include `game` (tools/check_deps.py); `game` still never includes `runtime`.
- The editor has no RmlUi layer: during Play the façade's UI calls are recorded by `GameOverlay` and drawn as ImGui boxes over the Viewport. Play input drives the façade's actions while the pointer is over the Viewport or captured (a click captures it, Esc, Pause or Stop give it back).
