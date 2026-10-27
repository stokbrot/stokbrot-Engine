# Editor: what is missing for day-to-day work

Found by driving the editor headless through the real workflows (create a project, import a model, place and
move things, edit components, save, play, undo). Sizes: S = under a day, M = a few days, L = a week or more.
Priorities: P1 = you hit it in the first hour, P2 = you hit it in the first week, P3 = polish.

## P1: blocks normal work

| # | Item | Size | Notes |
|---|---|---|---|
| 2 | Copy / paste (Ctrl+C / Ctrl+V); duplicate (Ctrl+D) is done | S-M | Duplicate = prefab round trip in one undo step. |
| 4 | Add Model to Scene places the entity at the origin | S | Place it in front of the editor camera or at the picked ground point. |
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
| 15 | RmlUi UI in Play (the ImGui overlay for prompts and popups is done) | M | `runtime/gameplay_glue.hpp` is shared with the player. |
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

4 (place in front of the camera), 6 (snapping), 2 (copy/paste), then 8, 7 and 15. Items 4 and 6 together are about a day and remove most of the daily friction.
