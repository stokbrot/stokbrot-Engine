# Checks only a human can do

The 🧑 items of the task list, with exact steps. Run them from the repository folder in a VS 2022 developer shell. Everything
here uses the `dev` build (`cmake --preset dev && cmake --build --preset dev`); the `release` and `debug` builds have no Tracy.

**Status 2026-10-22:** the phase gates 6c, 6d, 6e, 6f and the editor checks 6g were done by hand and passed (6c: the UI overlay does not react to
the mouse in the player, which is expected). Note the Sponza GUID changes when `build/<preset>/sponza_work` is recreated (`stok_cooker scan`
prints it), and Sponza runs need `--user-dir build\dev\sponza_work\user` (the cooked cache lives there). Measured for 6f.6 (Sponza, 1280x720, sky):
scene pass 16.1 ms, all passes 17.5 ms, frame average 15.4 ms; the Phase 5 frame budget is still to be decided.

## 1. Look at the Tracy trace (Task 1.9)

The Tracy *client* is built into the `dev` programs; the *viewer* is a separate program that is not installed here.

1. Download `windows-0.14.1.zip` from https://github.com/wolfpld/tracy/releases/tag/v0.14.1 (the viewer version must match the
   client: 0.14.1) and unzip it anywhere, for example `C:\Tools\tracy`. The zip holds the profiler GUI and some command-line
   tools (not unpacked or run for this document: open the zip to see the exact names). `tracy.pdf` in the same release is the manual.
   (Alternative: `tracy[gui-tools]` in vcpkg builds the viewer from source; it pulls in about a dozen more libraries.)
2. Start the viewer first. The client runs in *on-demand* mode: it only records while a viewer is connected, so the program must be
   running when you connect (starting the viewer first and then the program also works: pick `stok_player.exe` in the list, or type
   `127.0.0.1` and press Connect).
3. Start something that runs long enough:
   - the player, which draws nothing yet but has a frame loop: `build\dev\bin\stok_player.exe --project projects\sandbox`
     (close its window when done). You should see a `frame` zone per frame with `tick` and `present` inside, `Window::pollEvents`,
     and a frame marker every iteration.
   - the job system on all cores: `build\dev\bin\stok_jobs_benchmark.exe --items 1000000 --repeat 200`. The timeline shows one row per
     thread with many `job batch` zones side by side while a `benchmark run` zone is open on the main thread: that is "parallelFor over a
     million items uses all cores, and Tracy shows it".
4. In the viewer: the frame-time graph at the top shows the frame marks, the timeline below has one row per thread with the zones, and
   there is a statistics view with the time spent per zone (menu names vary a little between versions; see the manual).

## 2. Verify the timing (Task 1.7)

*Exactness* is proven by tests (the integer clock gives exactly `floor(simulated seconds x rate)` ticks, checked over a million frames
and with random frame times). To see it with your own eyes in a real run, let the player report its own loop time:

```
build\dev\bin\stok_player.exe --headless --frames 300 --set app.frame_sleep_ms=10 --stats timing.json
```
Open `timing.json`; in `counters`:

- `sim.wallNanoseconds`: how long the loop really took (without start-up and shutdown, which cost about 0.8 s on this machine and are NOT part of it).
- `sim.simulatedNanoseconds`: the time the simulation advanced. It must be at most the wall time and trail it by about one frame
  (the last frame's sleep). Measured here: wall 3434.5 ms, simulated 3418.4 ms.
- `sim.ticks`: must equal `floor(sim.simulatedNanoseconds x sim.tickRate / 1e9)` exactly (measured: 205 = floor(3.4184 s x 60)).

Drop `--headless` to run the same loop with a real window (leave it focused: a window that is minimized or unfocused sleeps and
does not count frames, `sim.skippedFrames` shows how often). In Tracy the `tick` zones should sit at a steady 16.67 ms spacing.
Dragging the window (a long stall) must NOT make a burst of ticks: a frame longer than `sim.max_frame_time_ms` (250) is clamped, so at
most 15 ticks follow; `sim.clampedFrames` counts them.

Deterministic variant (no sleeping, no real time): `--fixed-dt 0.016666667 --frames 600` gives exactly 600 ticks.

## 3. Verify raw mouse input (Task 1.8)

The device layer reads raw motion in relative mouse mode; nothing in the engine uses it yet, so check it with the input trace:

```
build\dev\bin\stok_player.exe --relative-mouse --set app.frame_sleep_ms=10 --frames 1500 --input-trace mouse.json --stats mouse_stats.json
```
This opens a real window (about 15-25 s), hides and captures the pointer, and writes the motion of every frame. Keep the window focused
(unfocused frames are skipped and do not count). Alt+F4 closes it early. `mouse_stats.json` has `run.relativeMouse: true` if the video driver accepted
relative mode. Then summarize (PowerShell):

```
$t = Get-Content mouse.json -Raw | ConvertFrom-Json
"frames {0}, frames with motion {1}, total dx {2}, total dy {3}, largest single-frame dx {4}" -f $t.frames.Count,
  @($t.frames | Where-Object { $_.mouse.dx -ne 0 -or $_.mouse.dy -ne 0 }).Count,
  ($t.frames.mouse.dx | Measure-Object -Sum).Sum, ($t.frames.mouse.dy | Measure-Object -Sum).Sum,
  ($t.frames.mouse.dx | Measure-Object -Maximum).Maximum
```
**The test that proves "no OS acceleration":** move the mouse exactly one inch (2.54 cm, use a ruler) to the right and stop, once *slowly* (about
2 s) and once *fast* (a flick). Repeat with `--relative-mouse` and look at the total `dx`:

- Raw input: both runs should give nearly the same total, however fast you moved, and the total should be close to your mouse's DPI
  (about 800 counts per inch for an 800 DPI mouse, 1600 for a 1600 DPI one). This is what to expect from raw motion and what the
  SDL headers promise (relative motion is unscaled unless `SDL_MOUSE_RELATIVE_SYSTEM_SCALE` is set); it has NOT been measured on a real
  mouse yet (that is this check), so if the two totals differ a lot, that is a finding to report.
- With OS pointer acceleration the fast move would give a much larger total than the slow one. You can see that effect by running the
  same experiment WITHOUT `--relative-mouse` (the trace then holds ordinary, accelerated pointer deltas), with "Enhance pointer
  precision" switched on in Windows mouse settings.

Also check: horizontal motion to the right is positive `dx`, down is positive `dy`; the wheel gives `wheelY` positive when scrolled away from you;
buttons appear in `down`/`pressed`/`released`.

## 4. Window behaviour on your display (Task 1.7)

`build\dev\bin\stok_player.exe --project projects\sandbox`: the window opens (1280x720, title with the project name); resize it (nothing visible
changes yet, there is no renderer; the window state is covered by tests); minimize it and wait: the loop sleeps
(`app.background_sleep_ms`) and the CPU use drops to near zero; restore it: no burst of ticks; close it with the X button: the player prints
its summary and exits with code 0.

## 5. Gamepad (Task 1.8)

Plug in a gamepad and run `build\dev\bin\stok_player.exe --frames 1500 --set app.frame_sleep_ms=10 --input-trace pad.json`; move the
sticks and press buttons. In `pad.json` look at `gamepads[0]`: sticks go from -1 to 1 with right and **up** positive, the dead zone
(`input.gamepad_deadzone`, default 0.15) makes small deflections read exactly 0, triggers go from 0 to 1. The log shows
`gamepad 0 connected: <name>` when you plug it in. (Tested without hardware through an SDL virtual gamepad only.)

## 6b. Swapchain on your display (Task 2.5)

`build\dev\bin\stok_player.exe --project projects\sandbox`: a window with the clear colour opens. Drag-resize it hard, maximize, minimize and restore:
the colour must never flicker black, stretch or tear, the log must show `swapchain WxH ...` lines and no `[error]`/validation lines. Try
`--set gpu.present_mode=mailbox` (and `immediate`, `fifo_relaxed`): the log says which mode you actually got. Exit code stays 0.
Note: while presenting, `app.frame_sleep_ms` no longer applies (vsync paces the loop).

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

### 7a. After Task 7.6 (character controller)

The numbers are tested (stairs, slopes, jump height, crouch). What no test can say is how it feels. Once the character is wired to input and a camera (Task 7.7 and the player), in a real window with a mouse and keyboard: does walking start and stop crisply, is the jump height and air time right for the game, do stairs and slopes feel smooth (no camera jitter on steps), does crouching under low geometry feel fair? Tune `PhysicsCharacterDesc` and add acceleration in the game layer if instant velocity feels too stiff.

### 7b. After Task 7.9 (audio)

The mixing is tested with numbers; what only ears can judge. Run `build\devin\stok_player.exe --audio-demo 12` with headphones (it plays on the default device, no window): does the hum circle you (front, right, behind, left, twice) with the pan and volume you expect, do the footsteps alternate left and right with audible variation (three sounds, small pitch and volume changes), is there any crackle or click (a click at the hum's loop point or when a footstep starts would be a bug), is the loudness comfortable? Also unplug the headphones during a run: it should keep going or fail with a clear message, not hang.

### 10. After Phase 10 (performance gate)

Play the export (or `buildeleasein\stok_player.exe --project projects/fps_game`) in a real window with `--set perf.overlay=1` and judge smoothness: is it steady, does anything hitch when you turn fast or enter a new room? Try `--set render.max_fps=60` and `--set gpu.present_mode=mailbox`. Optionally run `--benchmark level` on a second PC to get min-spec numbers. Not built and left to this gate (decisions 087, 088, 090): parallel command recording and a render thread, texture streaming, `render.frames_in_flight`, `render.low_latency` and the input-to-photon estimate; build them only if you see CPU-bound frames, texture memory trouble or latency you can feel. Meshlets (`render.meshlets=1`, decision 086) are opt-in and measured slower on the current scenes.

### 11. After Phase 11 (visual-quality gate)

**You judge the looks.** The numbers (goldens, frame times) say that nothing broke and what each feature costs; they cannot say whether a picture is
pleasant, and tuning radius, intensity or weights by numbers alone gives poor results. Run everything in a real window on your monitor (the agents only
ran headless), use the `release` build (`cmake --preset release && cmake --build --preset release`; `build\release\bin\stok_player.exe`) and tick the
boxes at the end. Every cvar below can be given as `--set name=value` on the command line, or you change the main ones in the in-game settings (below).

**How to launch.**
- fps_game with a preset (a window opens): `build\release\bin\stok_player.exe --project projects\fps_game --set render.quality=low` (also `medium`, `high`, `ultra`;
  `high` is the default; add `--set game.start_menu=true` for the main menu). The cooked cache must exist: `build\release\bin\stok_cooker.exe cook --project projects\fps_game` once.
- sandbox: `build\release\bin\stok_player.exe --project projects\sandbox --set render.quality=high` (fly camera: hold the right mouse button, WASD/E/Q, Shift faster).
- Test scenes without a project: `build\release\bin\stok_player.exe --set render.test_scene=NAME` with NAME one of `spheres`, `shadows`, `many_lights`, `decals`, `particles`, `gtao`, `probes`, `ssr`, `fog`.
- Settings menu: Esc in the game (pause) or the main menu, Settings, block "Graphics" on the right: Quality, Render scale, Anti-aliasing (TAA), Occlusion (GTAO),
  Reflections (SSR), Fog. Quality applies at once; "Restart needed for some changes" appears when the shadow map size, anisotropy or particle pool differ
  from the running ones (close and start again). A toggle that differs from the level shows the Quality as "Custom". Back saves `user://user.cfg`.
- Debug views (`--set render.debug_view=NAME`, or the dropdown with `--set render.ui=true`): `none, normals, base_color, roughness, metallic, ao, emissive,
  cascades, shadow_atlas, overdraw, light_count, wireframe, lighting_only, ibl_only, depth, entity_id, velocity, taa_rejection, render_scale, clusters,
  decals, particles, gtao, reflections, ssr, lightmap, fog`.
- Frame time: add `--set perf.overlay=1` (graph and pass table). The agents' numbers per preset: docs/TASKS.md, "Frame-time table".

**Before/after pictures.** `docs/visual_gate/phase11/before_taa/` (before Task 11.2 turned TAA on) and `before_gtao/` (before Task 11.7) hold the old goldens;
the file of the same name in `tests/golden/` is the picture now. Open both and look at: edges of the spheres and the skinned enemy (smoother now), the contact
under objects (darker now with GTAO), `taa_320x180.png` and `taa_rejection_320x180.png`. Ask: is the new picture better, or only different?

**What to look for per feature.**
1. **TAA (`render.taa`, on in medium, high, ultra).** Walk and turn in the fps_game level. Good: no crawling or shimmering on thin edges, wires, stairs. Bad: ghost trails
   behind the moving enemy or the view model, smearing when you turn fast, a soft picture overall. Compare `--set render.taa=false`. `render.debug_view=taa_rejection`
   shows where history is thrown away (fast movers and disocclusions, not everywhere). `render.taa.weight` (default 0.1: smaller = smoother but ghosts more) is the tuning knob.
2. **FSR upscale (`render.scale`).** `--set render.scale=0.67` (low) and `0.77` (medium) against `1`. Good: a bit softer than native but text and edges stay clean, the sharpening
   (`render.sharpness`, auto 0.9 when scaled) does not ring. Look at the HUD text (drawn at full size after the upscale), far geometry, thin lines. Is 0.67 acceptable as the `low` preset?
   Also with `--set render.taa=false` (the plain EASU path).
3. **Many lights (`render.clustered`).** `--set render.test_scene=many_lights`: 240 lights, the same picture as `--set render.clustered=false` (which is slower).
   Look for squares in the light with `--set render.debug_view=clusters` and for lights that pop on or off when you move.
4. **Decals (`render.decals`).** Shoot a wall and the floor in fps_game: bullet holes sit on the surface without floating, stretching, or showing on the far side of a thin wall; they fade at
   the edges and when old. `render.test_scene=decals` and `--set render.debug_view=decals`.
5. **Particles (`render.particles`).** Muzzle flash and impact sparks in fps_game: readable, not too bright or too long, soft where they meet geometry (no hard cut lines), additive
   sparks do not wash out the picture. `--set render.test_scene=particles`.
6. **GTAO (`render.gtao`).** `--set render.test_scene=gtao` and the level: soft contact shadow where objects touch the floor and in corners, no halo around objects, no visible
   noise or grid on far flat ground (a faint grid is known). On flat open ground the AO term reads about 0.96 (not exactly 1: the angle bias leaves 2 to 4 percent); that must not show as
   a darker patch. `render.debug_view=gtao` shows the term alone. Knobs: `render.gtao.radius`, `render.gtao.intensity`.
7. **Reflection probes (`render.reflection_probes`).** `--set render.test_scene=probes`: the metal sphere shows the room around it, not only the sky; at the box edge the reflection blends
   over the blend distance without a visible seam. `render.debug_view=reflections`.
8. **SSR (off by default: `--set render.ssr=true`, or Reflections On in the menu).** `--set render.test_scene=ssr` (mirror floor) and the level: reflections of walls and props on glossy floors,
   no streaks at the screen edge, no flicker in motion. It costs 1.7 to 3.9 ms, which is why it is off in every preset: decide if the look is worth it. Knobs: `render.ssr.max_steps`,
   `render.ssr.thickness`, `render.ssr.intensity`.
9. **Lightmaps (`render.lightmaps`).** Needs a GPU with ray queries (the RTX 3060 Ti has them). Bake the Cornell box once and look at it (cmd shell, repository folder):
   ```
   python tests\gi_box.py "%TEMP%\gi_box_demo"
   build\release\bin\stok_player.exe --headless --bake-lightmaps --project "%TEMP%\gi_box_demo" --user-dir "%TEMP%\gi_box_user" --set lightmap.bake.samples=128
   build\release\bin\stok_player.exe --project "%TEMP%\gi_box_demo" --user-dir "%TEMP%\gi_box_user" --scene "%TEMP%\gi_box_demo\scenes\gi_box.scene"
   ```
   (the bake prints its time; 256 samples is the default, more samples = less noise). Good: red and green colour bleed onto the white floor and boxes, soft shadows under the boxes,
   no seams on the chart borders, no black texels at the edges, no light leaking in the corners. Compare with `--set render.lightmaps=false` (flat ambient) and
   `--set render.debug_view=lightmap` (the raw baked light). The fps_game level has no bake yet. A separate fix pass for the baker is under way: judge what is on `main`.
10. **Volumetric fog (off by default: `--set render.fog=true`).** `--set render.test_scene=fog` and the level with `--set render.fog.density=0.02` (default 0.02; try 0.005 and 0.05):
    light shafts in the sun, soft falloff with distance, no banding in the dark, no flicker when you turn, no blocky froxel look. Knobs: `render.fog.height`, `render.fog.height_falloff`,
    `render.fog.color`, `render.fog.anisotropy`, `render.fog.max_distance`. Costs about 0.15 ms.
11. **Presets as a whole.** Play the same two minutes of the level at `low`, `medium`, `high`, `ultra`: the differences you see (shadow sharpness, aliasing, softness, AO, reflections) should match
    what the presets claim, and `low` should still look acceptable. Is `ultra` worth having (it only adds bigger shadow maps and a bigger particle pool)?
12. **Settings menu.** Change the Quality in the menu while playing: the picture changes at once (not for the restart-needed rows), "Custom" appears after a single toggle, the choice survives quitting and
    starting again (`user://user.cfg`), and Back returns to where you came from (main menu or pause).

**Checklist (pass / fail, write what you saw):**
- [ ] TAA is stable, no ghosting that bothers you (1)
- [ ] FSR at 0.67 is acceptable for `low`, 0.77 for `medium` (2)
- [ ] Many lights: no cluster artefacts (3)
- [ ] Bullet holes look right (4)
- [ ] Muzzle flash and sparks look right (5)
- [ ] GTAO contact shadows look right, no halos or visible flat-ground patch (6)
- [ ] Reflection probes blend without seams (7)
- [ ] SSR looks good enough to be worth its cost, or stays off (8)
- [ ] Lightmaps: colour bleed, no seams, no leaks (9)
- [ ] Fog looks good at some density, no flicker (10)
- [ ] The four presets look different in the right way, `low` is acceptable (11)
- [ ] The Graphics block of the settings menu works and is saved (12)
- [ ] No Vulkan validation messages in the console during all of the above
- [ ] The frame rate feels smooth on `high` at your monitor's resolution (`perf.overlay=1`)

Note what needs tuning (cvar and the value you prefer); the defaults and the preset table in `engine/src/render/quality.cpp` should be changed from your notes, not from numbers.

## 6. Things that need other machines or tools

- **ThreadSanitizer** for the job system (Task 1.6): not available with MSVC. Needs a Linux CI job or a Linux/WSL build with clang; see decision 007.
- **Other GPUs and drivers**, RenderDoc: Phase 2.
