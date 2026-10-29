# Stokbrot Editor: beginner guide

Everything here was checked against the code in `editor/src/` (and the headless `editor_smoke` test). What is
not there yet is listed at the end; the longer wish list is in [EDITOR_TODO.md](EDITOR_TODO.md). How the
editor is built is in [ARCHITECTURE.md](ARCHITECTURE.md), section "The editor".

## 1. Start and create a project

Run `build\dev\bin\stok_editor.exe`. With no arguments you get the **project browser**:

* **Recent projects** (click to open), a path box (a `.stokproj` file or its folder), and **New project**: name,
  location (default `Documents\Stokbrot Projects`). Every project is the same: a scene
  `scenes/main.scene` with a `Main Camera` and a `Sun`, and a `code/` folder ready for **Code > New Component**.
* From the command line: `stok_editor --project path\to\Game.stokproj`, or without a window
  `stok_editor --new-project MyGame [--dir D]`.

The window title and the status bar show the project name. A trailing ` *` means the scene has unsaved changes.

## 2. The window

| Panel | What it does |
|---|---|
| **Hierarchy** (left) | The entity tree (arrows fold children, guide lines, a kind tag and child count, a search box). Click selects; selecting in the viewport unfolds the parents. `+ Entity` opens the premade list (Empty, 3D Objects, Lights, Camera, Player) and selects the new entity; rename with F2 or a double click; right click gives Create Child / Delete; drag one entity onto another to make it a child (drop on empty space = root). |
| **Viewport** (middle) | The scene as the renderer draws it. Toolbar: Move (W), Rotate (E), Scale (R), the snap magnet (Move 0.5 m, Rotate 15 degrees, Scale 0.1; **Ctrl** while dragging flips it; cvars `editor.snap.*`), Play, Pause/Resume, Stop, Play Standalone. |
| **Inspector** (right) | Every component of the selected entity, a widget per field. `Add Component` at the bottom; right click a component header to remove it. |
| **Assets** (bottom tab) | Tiles for everything in `assets/`, name and type filter, size slider, cook progress. **Create** (or right click on empty space): UI Document (Empty, Main Menu or HUD: writes `ui/<name>.rml` and `.rcss` and opens the `.rml`), Scene, C++ Component. `ui/*.rml` shows as "UI" tiles; double click opens the file. The default font (Lilita One) is built in. |
| **Console** (bottom tab) | Tabs: Log (level, category and text filter), CVars (edit values live), Stats (frame times and counters). |

Panels can be dragged, docked and toggled in the View menu; View > Reset Layout restores the default. The
layout is saved between runs.

## 3. First ten minutes

1. **Add a model.** Copy a `.glb`/`.gltf` (or a texture) into `<project>/assets/`. The editor cooks it in the
   background: the status bar says `Cooking ABeautifulGame 12/43 textures`, the Assets panel shows a progress
   bar and **Cancel**. Cooking is `--fast` (textures at most 512 px) so the first look is quick; a plain
   `stok_cooker cook` later produces full-quality files for players. A model that is not cooked yet shows as
   a cube and is replaced when the cook finishes.
2. **Place it.** Right click the model's tile > **Add to Scene** (new entity with a MeshRenderer at the origin), or
   drag the tile onto a GUID field of the Inspector (for example `MeshRenderer.model`).
3. **Look around.** Hold the right mouse button over the viewport and use W/A/S/D, E/Q (up/down), Shift (faster),
   the wheel (fly speed). Middle button pans. Alt + left button orbits. The wheel alone zooms. Click an entity to
   select it, click the sky to clear. **F** moves the camera to look at the selection.
4. **Move it.** Press W, drag an arrow. E: drag a ring. R: drag an axis square, or the white centre box to scale
   all three axes (right/up grows, left/down shrinks). In the Inspector, the lock next to `Transform.scale` keeps
   the three values in proportion while you type.
5. **Edit components.** Change numbers in the Inspector (drag or Ctrl+click to type). Rotation is in degrees.
   A refused value (out of range, wrong type) changes nothing and says why.
6. **Undo mistakes.** Ctrl+Z / Ctrl+Y. A drag is one step; 256 steps are kept.
7. **Save.** File > Save Scene or **Ctrl+S**. The ` *` disappears.
8. **Play.** Press Play: the simulation runs in the editor world. Stop restores the scene exactly as it was; edits
   made during Play are not recorded and are lost.

Next: **[TUTORIAL_MENUS_PLAYER_SAVES.html](TUTORIAL_MENUS_PLAYER_SAVES.html)** starts a new project and builds a main menu, a player, checkpoints and a
door that switches levels, almost all with clicks. Components
defined by a game module are found in **Add Component**; after rebuilding the game restart the editor (it loads the
module dll once).

## 4. All shortcuts

| Keys | Where | Action |
|---|---|---|
| Ctrl+S | anywhere (not while typing) | Save Scene (not while playing) |
| Ctrl+Z | anywhere (not while typing) | Undo |
| Ctrl+Y, Ctrl+Shift+Z | anywhere (not while typing) | Redo |
| W / E / R | pointer over the viewport | Move / Rotate / Scale |
| F | pointer over the viewport, entity selected | Focus the camera on the selection |
| Delete | pointer over the viewport, or the Hierarchy focused | Delete the selected entity and its children |
| Right button + W A S D E Q, Shift, wheel | viewport | Fly camera (wheel = speed) |
| Middle button drag | viewport | Pan |
| Alt + left button drag | viewport | Orbit |
| Wheel | viewport | Zoom |
| Left click | viewport | Select / clear selection |
| Enter | GUID text field | Apply the typed GUID |

Keys never act while a text box has the keyboard or while you fly (right/middle button or Alt held).

## 5. Menus

* **File:** New Scene (asks for a name, saves into `scenes/`), Open Scene... (lists every `.scene` under the project;
  double click), Save Scene (Ctrl+S), Save Scene As..., Rename Scene..., Delete Scene... (Recycle Bin; the start scene is refused), Play Standalone, Project Settings... (its **Input** tab edits `config/input.json`: actions, bindings, press-a-key capture) (start scene is a
  dropdown of the same list, plus the `settings` table of the `.stokproj`), Close Project, Exit. The open scene's
  name is in the window title, the status bar and a dropdown in the viewport toolbar (click it to switch scenes).
  New / Open / Close Project / Exit / the window's close button ask **Save / Discard / Cancel** first when the
  scene has unsaved changes (` *`).
* **Play Standalone** (File menu and toolbar; the player window stays hidden until its first frame): saves the scene and starts `stok_player.exe` (next to the editor) in its
  own window with `--project` and `--scene`. Its log lines appear in the Console (category `player`). Only one at a time.
* **Play** (toolbar) runs the game inside the editor with the gameplay façade, physics and audio. Click in the
  viewport to give the mouse to the game (look, shoot, E to use); **Esc** gives it back. Sound and UI are drawn by a
  simple ImGui overlay, not by RmlUi, so it can look different from the player. `game::loadLevel` works in Play too (the scene is swapped in the play world); Stop restores the scene you were editing.
* **+ Entity** (Hierarchy; also the right click menu): **Empty**; **3D Objects** Cube, Sphere, Plane (a grey default material and a static collider; the files are written to `assets/primitives/` and cooked); **Lights** Directional, Point, Spot; **Camera**; **Player (first person)**: a `Player` with a walking `CharacterController` and a `Player Camera` that looks through its eyes (other cameras are switched off, so this view renders). Each is one undo step and the new entity is selected, not renamed.
* **Edit:** Undo, Redo, Duplicate (Ctrl+D), Rename (F2 or double click), Delete. **Multi-select:** Ctrl-click toggles, Shift-click adds (viewport) or selects a range (Hierarchy); the Inspector shows the components all selected entities share and an edit applies to all (differing values are marked "(mixed)"); the gizmo moves/rotates/scales all, Duplicate and Delete act on all; **Copy / Paste** (Ctrl+C / Ctrl+V) go through the system clipboard and work between scenes. Each action is one undo step.
* **Code** (needs a project with a `code/` folder): **New Component...** (name and fields, writes `code/src/<name>.cpp` in the `stok/game.hpp` form: struct, empty `update`, `STOK_COMPONENT`), **Build Code** (Ctrl+B: runs CMake and the compiler as a child process, output in the Console, double-click an error to open it at its line; the module is reloaded after a good build), **Open Code Folder**. The code is also built when you save a file under `code/src/` (cvar `editor.code.auto_build`, decision 118), and once when a project opens without a built module. Building needs the editor to run from an installed SDK (decisions 115, 116).
* **View:** show/hide panels, Reset Layout.
* **Help:** About.

## 6. Game modules and data files

* The game's C++ code is a DLL (`stokGetGameModule()`, see `stok/game/game_module.hpp`), made of several `.cpp` files that each register
  themselves with a `stok::ModulePart` (`stok/game/module_parts.hpp`). When a project opens, the editor looks for the module next to
  the editor exe (`findGameModuleFile`) and loads it. Components the game registers appear in `Add Component` with no editor
  code. **Code > Build Code** rebuilds and reloads the module (component values are kept); this is skipped while Play runs.
* Data files live in `project://data` (JSON, `DataStore`, decision 064) and reload when they change in the
  **player**. The editor has no data file editor: use a text editor.
* The editor does not run the game's own systems differently from the player: Play uses the same fixed-tick /
  frame loop, and both connect physics, navigation and audio to the façade through `stok/runtime/gameplay_glue.hpp` (decision 108).

## 6b. Prefabs

Hierarchy right click > **Create Prefab** writes `assets/<name>.prefab` and the entity becomes an instance (tag `prefab`). Prefabs show as tiles in the
Assets panel; drag one into the viewport to place it. Change one instance and choose **Apply to Prefab**: every other instance is updated and keeps its
own changed fields (for example its position). **Unpack Prefab** cuts the link. Children added to an instance are not kept by Apply.

## 7. Cooking, the Assets panel and the console

* Anything you put under `assets/` is scanned (`.meta` files with the GUIDs are written next to the sources) and
  cooked into `.cache/`. Change a file and it is cooked again within about a second.
* If a cook fails the status bar turns red (`Cook failed: path: message`); the Console log has the cooker's output
  (category `autocook`). After a cancel, **Cook now** starts it again.
* `editor.auto_cook=false` (Console > CVars, applies to the next project open) turns the background cook off.

## 8. Useful command lines (headless, for scripts and tests)

`--headless`, `--frames N`, `--width/--height`, `--screenshot out.png`, `--stats out.json`, `--user-dir DIR`
(never use your real user folder in tests), `--input-script file.json`, `--wait-for-cook`, `--reset-layout`,
`--perf-panel`, `--list-templates`, `--new-project`, `--templates-dir`, `--help` (there is one project template, `default`; `empty` and `game_code` are aliases).

## 9. What is NOT there (yet)

No box select; no snapping; no local/world toggle;
no prefab tools; no material editor; no drag from Assets into the Viewport; no native file
dialogs; no module hot reload or data file editing; no selection outline, light/camera gizmos or grid; no custom
fonts or DPI scaling. Priorities and sizes: [EDITOR_TODO.md](EDITOR_TODO.md).
