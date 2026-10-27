# Checks done (archive)

Moved from docs/HUMAN_CHECKS.md. These gates were done by hand and passed (status 2026-10-22).

## 6c. Phase 2 gate (Tasks 2.9 to 2.13)

1. `build\dev\bin\stok_player.exe --project projects\sandbox --set render.ui=true --set render.ui_test_window=true --set render.test_scene=textured_mips`:
   a window with a checker plane (blurry in the distance, no shimmering) and the dark/orange test window top left. Nothing flickers, log has no `[error]`.
2. Open the run in **RenderDoc**: passes `scene`, `blit`, `ui`, `present` appear as labelled groups; resources have names (`renderer.hdr`, `ui.atlas1`, ...).
   The HDR image has values above 1.0 only if a scene writes them (the test scenes do not; the unit test does).
3. Run with Vulkan **synchronization validation** (Vulkan Configurator: enable "Synchronization"), look at the log for any `SYNC-HAZARD`.
4. Different GPU / driver (if you have one): run `ctest --preset dev` and note differences in the goldens.

## 6d. Phase 3 gate (Tasks 3.1 to 3.8)

1. **Hot reload in a real window.** Cook a project first (`build\dev\bin\stok_cooker.exe cook --project projects\sandbox`), then run
   `build\dev\bin\stok_player.exe --project projects\sandbox --set asset.hot_reload=true --set render.debug_texture=<guid of a PNG in projects\sandbox\assets>`
   (GUIDs: `stok_cooker scan --project projects\sandbox`). Open the PNG in an image editor, change it, save: within about a second the window shows the new image
   and the log says `reloaded texture <guid>`. Save a broken file (rename a .txt to .png): the log shows `[error] hot reload: cooking ... failed`, the old image stays.
2. **Sponza next to the glTF Sample Viewer.** `python tools\fetch_test_assets.py`, then `ctest --preset dev -R golden_sponza` (first run cooks, about 3.5 minutes).
   Open `tests\golden\sponza_west_to_east_320x180.png` and the same view in the Khronos glTF Sample Viewer with "unlit" rendering: same geometry, textures
   right way up, foliage cut out (no black boxes around leaves), banners and arches in the same places.
3. **BC formats in RenderDoc.** Capture `stok_player.exe --project <cooked sponza project> --set render.debug_model=<guid> --set render.model_materials=1`
   (the cooked project is `build\dev\sponza_work\project` after step 2; GUID from `stok_cooker scan`): the Texture Viewer shows the 25 base colour
   textures as `BC7_SRGB`, 1024x1024, 11 mips, with no blocky artefacts beyond normal BC7 quality.
4. **Fly camera feel (Task 3.9).** Run the Sponza command from step 3 without `--headless` (or `--set render.test_scene=convention`): hold the right
   mouse button and look around (smooth, no jumps, the pointer is hidden while held and comes back on release), fly with WASD/E/Q, try Shift and the wheel.
   Tune `--set camera.look_sensitivity=...` / `camera.fly_speed=...` if the defaults feel wrong and note the values you like.
5. **API review of the `asset` module** (`engine/include/stok/asset/`): handles, states, `AssetManager`, `AssetWatcher`. Is this what the game and editor
   should program against? Things to question: `reload()` visible to callers, the upload budget cvar, the fallback assets.

## 6e. Phase 4 gate (Tasks 4.1 to 4.7)

1. **The sandbox scene in a real window.** Cook once (`build\dev\bin\stok_cooker.exe cook --project projects\sandbox`), then
   `build\dev\bin\stok_player.exe --project projects\sandbox`: the project's start scene `scenes/main.scene` opens (a crate with a smaller crate as its child,
   seen from the scene's camera entity). Fly with the right mouse button + WASD/E/Q. Nothing flickers, the pointer comes back on release, closing the window
   exits cleanly. Add `--save-scene %TEMP%\main_resaved.scene --frames 120 --headless`-style runs only if you want to compare files by hand.
2. **Review the file format.** Open `projects/sandbox/scenes/main.scene`: is this what you want to diff, merge and hand-edit (sorted by GUID, every field written,
   enum names, GUID references)? Decision 028 lists what was rejected. Changing it later bumps the file version, so now is the cheap moment.
3. **Review the public API** (`engine/include/stok/scene/`, `runtime/`, `core/event_bus.hpp`): `World` (stages, `events()`), the components, `TypeRegistry`
   (`registerComponent<T>("name").field(...)`), `saveScene*/loadScene*`, prefabs, `SceneRuntime`. The editor (Phase 6) and Lua (Phase 8) build on these.
   Things to question: components as plain data with GUID asset references, `Entity` as a raw `entt::entity`, the closed field-type set (no arrays or nested
   structs yet), prefabs without nesting or overrides.
4. **Interpolation by eye.** Run a scene with a moving parent at a low tick rate (`--set` the project's `fixedTickRate` in `project.cfg` to 10, move something from
   a system) and check the motion looks smooth between ticks (the unit tests check the maths, not the look).

## 6f. Phase 5 gate (Tasks 5.1 to 5.10)

1. **glTF Sample Viewer comparison.** Load the same model (e.g. DamagedHelmet, FlightHelmet, NormalTangentTest) in the Khronos glTF Sample Viewer and in
   the player (`--set render.debug_model=<guid> --set render.environment=user://venice_sunset_1k.hdr`, tonemapper `neutral`). The materials should read the same
   (metal, roughness, normal maps, emissive); small differences in the light and bloom are expected.
2. **Shadows by eye in a window.** `render.test_scene=shadows` and `local_shadows` (and Sponza with a shadow-casting sun): look for acne (stripes on lit surfaces),
   peter-panning (shadows detached from their casters) and shimmer when the camera moves (try `render.shadow.stabilize=false` to see the difference).
3. **RenderDoc capture** of one frame (Sponza, sky, shadows): the passes appear in the order of the graph (ibl, shadow, shadow_atlas, depth_prepass, scene,
   post, tonemap, ui), no pass is empty, the barriers are where you expect them.
4. **Sync validation in a window.** `STOK_SYNC_VALIDATION=1` and a windowed player run for a minute (resize the window, switch debug views with the overlay
   dropdown: `--set render.ui=true`): zero messages in the log.
5. **Review the render graph code** (`engine/src/render/render_graph.*`, decision 029) and the view-model/owner rules (decision 038).
6. **Performance.** The frame time is not tuned yet (the stats and Tracy are there: `gpu.pass.*.us`); decide what the Phase 5 budget should be before Phase 6.

### 6g. After Task 6.1 (editor shell, project browser, templates)

Nothing of the editor was run in a visible window; all tests are headless. By hand, once, in a real window (`build\dev\bin\stok_editor.exe`):
1. **Project browser.** Click into Name, type a name, press Create project: a folder appears under Documents\Stokbrot Projects and the workspace opens. Close Project (File menu) goes back; the project is in the recent list; double-click it opens it. A bad name (type `a/b`) shows the red reason and the button stays disabled.
2. **Docking.** Drag a panel tab next to another, drag one out of the dockspace, close one and bring it back from the View menu; quit and start again: the layout is where you left it. View > Reset Layout restores the default.
3. **Look.** Is the theme readable on your monitor (text size at 100% and at your Windows scale)? Resize the window: the picture is stretched (the target does not follow yet, Task 6.2), the pointer must still hit the buttons.
4. **Feel.** Hold a key in a text field (repeat), paste a path with Ctrl+V into "Open a project".
