# Editor: what is missing for day-to-day work

Found by driving the editor headless through the real workflows (create a project, import a model, place and
move things, edit components, save, play, undo). Sizes: S = under a day, M = a few days, L = a week or more.
Priorities: P1 = you hit it in the first hour, P2 = you hit it in the first week, P3 = polish.

## Fixed in this pass (Task 12.x follow-up)

| What | Where |
|---|---|
| The viewport model looked transparent (the dockspace window drew a 94% background over the picture) | `editor_shell.cpp`, numeric test in `editor_smoke.py` |
| Uniform scale: lock toggle on `Transform.scale` and a centre box on the Scale gizmo | `scene_panels.cpp`, `gizmo.cpp`, `viewport_tools.cpp` |
| No sign that the scene has unsaved changes: the project name and window title now end with ` *`, closing logs a warning | `scene_editing.*` (`revision()`), `editor_scene.*` (`dirty()`), `main.cpp` |
| No way to look at the selection: F over the viewport focuses it | `viewport_tools.*`, `editor_camera.*` |
| Delete only worked in the Hierarchy: it now also works over the viewport | `viewport_tools.cpp` |
| First cook of a big glTF took minutes with no feedback | decision 101 (parallel textures, `--fast`, progress, Cancel) |

## P1: blocks normal work

| # | Item | Size | Notes |
|---|---|---|---|
| 1 | Close/quit with unsaved changes asks (Save / Discard / Cancel) | S | Only a log warning now. `EditorScene::dirty()` is ready. |
| 2 | Duplicate entity (Ctrl+D) and copy/paste | S-M | Needs a "serialise subtree to text, load under new GUIDs" helper; the scene text round trip exists (`saveSceneToString`). |
| 3 | Rename an entity in the Hierarchy (F2 / double click) | S | Today only through `Name.value` in the Inspector. |
| 4 | Add Model to Scene places the entity at the origin | S | Place it in front of the editor camera or at the picked ground point. |
| 5 | New Scene / Open Scene / Save Scene As | M | Only the project's `startScene` can be edited and saved. Needed for every project with more than one level. |
| 6 | Snapping for Move / Rotate / Scale (hold Ctrl, or a toolbar toggle with a step cvar) | S | `Gizmo` is pure maths, so a step is a few lines plus a unit test. |
| 7 | Multi-selection (Ctrl+click, box select) | M | `SceneEditing` has one `selected_`; gizmo, inspector and undo assume one entity. |

## P2: slows the first week

| # | Item | Size | Notes |
|---|---|---|---|
| 8 | Prefab and asset drag from the Assets panel into the Viewport (drop = place at the cursor) | M | The payload `stok.asset` exists; only inspector fields accept it. Prefabs have no editor support at all (create from selection, instantiate, apply). |
| 9 | Local/World space toggle for the gizmo, pivot at selection centre | S-M | Gizmo always uses the entity's own axes for Scale and world axes for Move. |
| 10 | Material editor (assign, edit parameters, live preview) | L | Materials are text files; only the GUID field accepts them. |
| 11 | Asset pickers: search list instead of drag/paste for GUID fields | M | Drag works; pasting a GUID is the only other way. |
| 12 | Array / list fields in the inspector, and `Vec2/Vec4/quat` Euler edge cases | M | Check what game components need before building. |
| 13 | Edit data files (`project://data`) and game module reload inside the editor | M | The module is loaded once at project open (a library is never unloaded); data files hot reload only in the player. |
| 14 | Camera bookmarks, "frame all" (Shift+F), top/front/side views | S | Only F on a selection exists. |
| 15 | Play: start with the scene's camera/game input, show game view not editor camera | M | Play runs the simulation but you still look through the editor camera. |
| 16 | Undo for Project Settings and CVar edits | S | Both bypass the history by design; at least mark them in the UI. |
| 17 | Reveal in Explorer, Reimport, Delete asset from the Assets panel | S-M | The Assets panel is read only. Importing is "copy the file into assets/". |
| 18 | Native file dialogs (open project, add asset) | M | SDL3 has `SDL_ShowOpenFileDialog`; the browser takes a typed path now. |

## P3: polish

| # | Item | Size |
|---|---|---|
| 19 | Fonts, icons, DPI scaling | M |
| 20 | Hierarchy: search, drag to reorder siblings, visibility/lock toggles | M |
| 21 | Autosave / crash recovery of the scene | S |
| 22 | Selection outline in the viewport (the id pass exists) | M |
| 23 | Light, camera and collider gizmos (icons and wire shapes) | M |
| 24 | Grid and axis widget in the viewport | S |
| 25 | Keyboard shortcut list in the UI (Help > Shortcuts) | S |
| 26 | Terrain/lightmap bake buttons in the editor (cooker commands exist) | M |

## Known limits worth knowing

* Cooking: external files a model refers to (`.bin`) are not tracked; an `--fast` cooked file is replaced
  by a full-quality file only by a plain `stok_cooker cook` (the build for players).
* Two known flaky/failing tests unrelated to the editor: `golden_models`, `scene_player`, `scene_roundtrip`,
  `hot_reload` (they failed before this work).

## Suggested order

1 (ask before closing), 4 (place in front of the camera), 3 (rename), 2 (duplicate), 6 (snapping), 5 (scenes),
then 8 and 7. Items 1, 3, 4 and 6 together are about two days and remove most of the daily friction.
