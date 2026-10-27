# Editor TODO, finished items (archive)

Moved from docs/EDITOR_TODO.md.

## Fixed in this pass (Task 12.x follow-up)

| What | Where |
|---|---|
| The viewport model looked transparent (the dockspace window drew a 94% background over the picture) | `editor_shell.cpp`, numeric test in `editor_smoke.py` |
| Uniform scale: lock toggle on `Transform.scale` and a centre box on the Scale gizmo | `scene_panels.cpp`, `gizmo.cpp`, `viewport_tools.cpp` |
| No sign that the scene has unsaved changes: the project name and window title now end with ` *`, closing logs a warning | `scene_editing.*` (`revision()`), `editor_scene.*` (`dirty()`), `main.cpp` |
| No way to look at the selection: F over the viewport focuses it | `viewport_tools.*`, `editor_camera.*` |
| Delete only worked in the Hierarchy: it now also works over the viewport | `viewport_tools.cpp` |
| First cook of a big glTF took minutes with no feedback | decision 101 (parallel textures, `--fast`, progress, Cancel) |

## Finished in P1 (round 2)

| # | Item |
|---|---|
| 1 | DONE (round 2): close/quit/new/open ask Save / Discard / Cancel | S | `SceneFiles` (editor/src/scene_files.cpp). |
| 3 | DONE (round 2): rename with F2 / double click | S | |
| 5 | DONE (round 2): New Scene / Open Scene (picker) / Save Scene As, start scene dropdown | M | |
