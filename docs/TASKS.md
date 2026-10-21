Each task should take one agent session . If a task fails twice, split it instead of retrying.

### Phase 0: Project setup and observability

**0.1 Environment check** ✅ done 2026-10-20 → docs/ENVIRONMENT.md
Goal: find out what the sandbox can do. Deliver `docs/ENVIRONMENT.md`: compiler versions, CMake/Ninja, `vulkaninfo` summary (is a software Vulkan device present?), network access to vcpkg/GitHub, available sanitizers.
Acceptance: file exists with real command output. Human check: read it; decide which tasks become 🧑.

**0.2 Repository skeleton and presets** ✅ done 2026-10-20
Goal: layout from Roadmap v2 (engine/include, engine/src, editor, player, cooker, shaders, projects/sandbox, projects/fps_game), CMake presets (debug, development, release), vcpkg manifest, .clang-format, .gitignore.
Acceptance: `cmake --preset dev && cmake --build --preset dev` succeeds; four targets print a line. Out of scope: any engine logic.

**0.3 Shader build step** ✅ done 2026-10-20
Goal: custom CMake step compiles every top-level `.slang` to `.spv` with `slangc`; errors fail the build.
Acceptance: a broken shader fails the build with the compiler message; a good one produces `.spv`.

**0.4 Architecture guardrails** ✅ done 2026-10-20
Goal: CMake only exposes `engine/include` publicly; a script (`tools/check_deps.py`) fails if a header violates the dependency direction or if projects include private headers. Add `-Werror` for own code.
Acceptance: introducing a forbidden include makes the check fail (demonstrate and revert).

**0.5 Agent observability harness** ✅ done 2026-10-20 (most important task in Phase 0)
Goal: player flags `--headless`, `--frames N`, `--screenshot path`, `--stats path.json` (frame times, counts), `--input-script path.json`, `--seed`, deterministic exit codes. Initially it just runs an empty loop and writes the JSON.
Acceptance: `player --headless --frames 10 --stats s.json` exits 0 with valid JSON; ctest runs it.

**0.6 Project file and `Project` class** ✅ done 2026-10-20
Goal: `.stokproj ` JSON (name, engineVersion, startScene, settings), loader, path resolver; sandbox and fps_game projects exist.
Acceptance: unit tests for parsing, invalid files, version mismatch; `player --project projects/sandbox` logs the name.

**0.7 Conventions and decision-record docs** ✅ done 2026-10-20 (🧑 human check pending: read CONVENTIONS.md and ARCHITECTURE.md)
Goal: `docs/CONVENTIONS.md`, `docs/ARCHITECTURE.md`, `docs/decisions/000-template.md`.
Acceptance: files exist; AGENTS.md links to them. Human check: read and adjust.

### Phase 1: Core and platform

**1.1 Logging, asserts, crash helpers.** ✅ done 2026-10-20 Categories, levels, file output, `ASSERT`/`VERIFY`. Acceptance: tests; failed assert breaks in debug and logs file:line.
**1.2 CVars and config files.** ✅ done 2026-10-20 Typed registry, engine→project→user config layers, save/load. Acceptance: unit tests incl. type errors and layering order.
**1.3 Virtual file system.** ✅ done 2026-10-20 Mount points (folder and later archive), `engine://project://user://cache://`. Acceptance: tests for mounting, precedence, missing files, path escape attempts (`../`).
**1.4 Memory tools.** ✅ done 2026-10-20 Frame arena, pool allocator, memory tags with stats. Acceptance: tests; zero allocations in a simulated frame (counter).
**1.5 Handle pool template.** ✅ done 2026-10-20 Generational handles. Acceptance: stale-handle tests, reuse tests, thread-safety documented.
**1.6 Job system.** ✅ done 2026-10-20 (TSan part: 🧑/CI, see decision 007) Thread pool, `parallel_for`, counters, single-thread fallback cvar. Acceptance: 1M-item sum correct; TSan clean; speedup measured and reported honestly. Struggle: races, deadlock on wait inside jobs.
**1.7 SDL3 platform layer and main loop.** ✅ done 2026-10-20 (🧑 pending: resize/minimize on a real display) Window, events, fixed-step loop with interpolation factor, clamped frame time, minimize handling. Acceptance: headless-compatible mode (dummy video driver) runs; test that N frames at fixed dt produce exactly the expected tick count.
**1.8 Input device layer.** ✅ done 2026-10-20 (🧑 pending: real mouse feel, a real gamepad) Keyboard/mouse/gamepad state, relative mouse mode, per-frame mouse delta, pressed/released edges kept until consumed by a fixed step. Acceptance: input-script playback test produces expected state sequence. 🧑 later: real mouse feel.
**1.9 Tracy integration.** ✅ done 2026-10-20 Zones, frame marks, optional build flag. Acceptance: builds with and without Tracy; stats JSON still produced.

#### Phase 1 report (finished 2026-10-20)

All of 1.1–1.9 pass their acceptance commands, run again on the final tree. Full suite: `ctest --preset dev` 195 tests, `debug` (ASan) 195,
`release` 193 (two assert-only cases are compiled out); `python tools/check_deps.py` clean. Order was 1.1, **1.9**, 1.2 ... 1.8 (Tracy early so
every later system has zones, decision 007). Acceptance evidence: 1.1 a failing `STOK_ASSERT`/`STOK_VERIFY` logs `file(line)` and exits 3;
1.2 layering project.cfg < user.cfg < `--set` seen end to end; 1.3 `..`, `nul`, `a.`, backslashes, unwritable mounts all refused;
1.4 a 1000-frame arena/pool simulation makes 0 heap allocations (per-thread counter, with negative controls); 1.5 randomized 200,000-step model
test; 1.6 17 job tests + benchmark 8.2x (release) / 9.0x (dev) on 12 hardware threads for the heavy workload, 5.2x for the light one; 1.7 600 frames of
1/60 s = exactly 600 ticks, and in real time 205 ticks = floor(3.418 s x 60); 1.8 scripted playback gives the exact expected per-frame and per-tick
sequence (press and release between two ticks is seen by the next tick); 1.9 `run.tracy` true in `dev`, false in `release`, no DLL there.

**Deviations from the plan (and why)**
- **Tracy is OFF in the `debug` (ASan) preset** (plan: on in debug and dev). With the Tracy client loaded, text still buffered in stdout was
  occasionally lost at process exit (about 2% of runs in `dev`, 30% under ASan). Workaround: the player flushes stdout itself before exiting;
  ASan builds do not link Tracy. Root cause not found (decision 008).
- **`--user-config PATH` became `--user-dir PATH`** (the folder behind `user://`; the user config is always `user://user.cfg`), once the VFS existed (decision 010).
- **cvar name `jobs.single_threaded`** (plan: `jobs.singleThreaded`): cvar names are lowercase with dots and underscores.
- **`InputScript` moved from `core` to `platform`** and grew from "count the events" to a validated schema v1 (decision 012): it needs the key names, and `core` must not depend on `platform`.
- **`Project::resolve()` was not unified with the VFS** (plan: one shared path check). It stays for the project loader; `project://` through the VFS is the stricter way for everything else.
- **No default log file** (plan: `user://logs`): logs go to the console unless `--log PATH` (a real path or `user://...`) is given.
- **`batchSize` of `parallelFor` is a hint**, not a minimum (enkiTS may split ranges smaller); only "disjoint and covering" is promised.
- **Added beyond the plan, for verification by hand:** `--fixed-dt`, `--input-trace`, `--relative-mouse`, the counters `sim.wallNanoseconds` and `sim.simulatedNanoseconds`, `docs/HUMAN_CHECKS.md`.
- **`app.frame_sleep_ms` (1 ms)** is a stand-in for vsync in real-time runs; remove it when the renderer paces the loop (Phase 2).

**Decisions** (docs/decisions/): 007 phase order + logging design + TSan deferral, 008 Tracy (public dependency, on-demand, off in release/debug), 009 cvar layers,
010 VFS strict paths and `--user-dir`, 011 integer fixed-step clock and event-driven window state, 012 input layer. Smaller ones, in the docs: test case names must
not contain `[ ]` or `;` (they break ctest discovery); `STOK_ASSERT` needs a message; one `STOK_PROFILE_ZONE` per scope.

**Known issues / open items**
- **ThreadSanitizer was never run** (MSVC has none): the 1.6 "TSan clean" criterion is open. Needs a Linux CI job or a clang build on Linux/WSL.
- **🧑 Not verified on real hardware:** a real display (resize, minimize, focus), raw mouse feel and absence of acceleration, a real gamepad, the Tracy viewer. Steps: `docs/HUMAN_CHECKS.md`.
- The `hello_triangle` sample still compiles with 8 `/W4` warnings (it is exempt from `/WX`) and is not part of the engine.
- IDE IntelliSense reports false errors (`std::format` missing, unknown macros): it does not use the CMake build settings. The compiler is the authority; pointing the IDE at `build/<preset>/compile_commands.json` fixes it.
- Frame-time stats are near zero because the frame body is empty until real systems exist; `run.fps` then only reflects the sleep.
- Running the player with `--project` creates `<project>/.cache/` (ignored by git).
- No minidumps yet (`installCrashHandler` only logs); that is Task 12.3.
- The test suite is slow to start: every doctest case is its own process (about 0.25 s each); the `release`/`debug`/`dev` full runs take several minutes each, so run them in the background.

### Phase 2: Vulkan bring-up and first renderer

**Prep: before any Vulkan task, the agent reads `docs/ENVIRONMENT.md` and runs `vulkaninfo`. If no device exists, install a software ICD first.**

**2.1 Instance, device, validation.** ✅ done 2026-10-20 (decision 013; `--headless-vulkan` is a stand-in until 2.4) vk-bootstrap, required features list, debug messenger → log. Acceptance: `player --headless-vulkan` creates/destroys device with zero validation messages; missing feature gives a clear error.
**2.2 VMA and resource module.** ✅ done 2026-10-20 (decision 014) Buffers/images with debug names and memory tags. Acceptance: create/destroy 1000 resources; leak report clean; stats show GPU memory per tag.
**2.3 Frame system and deletion queue.** ✅ done 2026-10-20 (decision 015) 2 frames in flight, per-frame command pools, fences, deletion queues. Acceptance: runs 10,000 empty frames, validation clean; deliberately deleted-in-use resource is caught in a test (or by validation).
**2.4 Offscreen render and screenshot readback.** ✅ done 2026-10-20 (decision 016) Render to an image, read back to PNG (works headless, no swapchain). Acceptance: clear color PNG matches expected pixel values. (This is how the agent "sees".)
**2.5 Swapchain and presentation.** ✅ done 2026-10-20 (decision 017; 🧑 real-display check pending, HUMAN_CHECKS 6b) Recreate on resize, minimize, present modes. Acceptance: scripted resize/minimize stress with validation on. 🧑 on a real display.
**2.6 Pipeline builder and shader loading.** ✅ done 2026-10-21 (decision 018) Dynamic rendering, pipeline cache to disk. Acceptance: hard-coded triangle golden image.
**2.7 Buffers, upload path, vertex pulling.** ✅ done 2026-10-21 (decision 019) Staging upload; mesh drawn from a buffer address. Acceptance: golden image of an indexed cube.
**2.8 Depth, reversed-Z, camera.** ✅ done 2026-10-21 (decision 020) Acceptance: unit tests for projection/view matrices; golden images of two overlapping cubes from fixed cameras; Y/winding convention test scene committed.
**2.9 Textures, mipmaps, samplers.** ✅ done 2026-10-21 (decision 021) Acceptance: golden image of a textured quad with visible mip transitions (checker at distance); sRGB gradient test reads back expected values.
**2.10 Bindless descriptor array.** ✅ done 2026-10-21 (decision 021) Acceptance: test shader samples 8 different textures by index → golden image.
**2.11 HDR target and blit.** ✅ done 2026-10-21 (decision 021) Acceptance: HDR image values above 1.0 survive until the blit (readback check).
**2.12a Debug names, labels, GPU timestamps.** ✅ done 2026-10-21 (decision 021) Acceptance: stats JSON contains GPU pass times (values only sanity-checked).
**2.12b ImGui overlay with theme.** ✅ done 2026-10-21 (decision 022) Acceptance: ImGui screenshot golden. (2.12 was split in two on 2026-10-20: one session each.)
**2.13 Clean shutdown.** ✅ done 2026-10-21 (tests `Shutdown: ...`, debug preset runs under ASan) Acceptance: validation leak report empty; ASan clean.
🧑 **Gate after Phase 2:** run on a real GPU, capture in RenderDoc, check validation incl. synchronization validation, note any driver differences.

### Phase 3: Assets and the cooker

**3.1 GUIDs and `.meta` files; asset database.** Acceptance: rename/move tests keep references; deleted files detected.
**3.2 Cooked file format and header.** Magic, version, type, GUID, size; reader/writer tests; version mismatch rejected.
**3.3 Mesh importer.** glTF via fastgltf, meshoptimizer passes, bounds, LODs. Acceptance: tests with the glTF sample models; numeric checks (triangle counts, bounds); cooked mesh renders correctly (golden).
**3.4 Texture importer.** Mipmaps and BC compression; sRGB flag. Acceptance: decode-back comparison within tolerance; formats verified. Struggle: choosing/building an encoder; depend on a library, don't write one.
**3.5 Materials and glTF material conversion.**
**3.6 Runtime asset manager.** Handles, refcounts, states, fallbacks, async loading on the job system. Acceptance: stress test with random load/unload; TSan clean.
**3.7 Hot reload.** Watcher → cook → reload into the same handle. Acceptance: scripted test modifies a texture; screenshot before/after differs.
**3.8 Load the Sponza test scene.** Acceptance: loads from cooked data under a target time (report measured value); golden image from a fixed camera. 🧑 compare to a reference render.

### Phase 4: Scene, entities, reflection

**4.1 World, EnTT, stage schedule** with Tracy zones per stage.
**4.2 Transform and hierarchy** with dirty propagation and previous matrices. Acceptance: tests for nested transforms, re-parenting, dirty flags (no recompute when unchanged).
**4.3 Render extraction and renderer switch to render list.** Acceptance: renderer headers no longer include scene headers (dependency check passes); golden image unchanged.
**4.4 Reflection registry with attributes.** Acceptance: registering a component exposes names, fields, ranges.
**4.5 Scene serialization (JSON) and prefabs.** Acceptance: round-trip tests (save → load → structural equality) including entity references via GUID.
**4.6 Event bus.**
**4.7 Game-defined component test.** A component defined in `projects/fps_game` appears in a saved scene (prepares Phase 8).

### Phase 5: Lighting, materials, render graph

**5.1 Material types/instances and material buffer.**
**5.2 Light buffer and PBR shading (single light).** Acceptance: metal/roughness sphere grid golden image compared against a stored reference; sRGB handling test.
**5.3 Depth pre-pass.** Acceptance: pixel-identical result to the single-pass version; overdraw count lower in stats.
**5.4 Cascaded shadow maps.** Acceptance: golden images; **shimmer test**: move camera by sub-texel amounts and assert shadow edge pixels don't change more than tolerance. 🧑 look for acne/peter-panning.
**5.5 Spot/point shadows in an atlas.**
**5.6 IBL precompute (compute shaders) and sky.** Acceptance: furnace test (white sphere in uniform white environment ≈ uniform).
**5.7 Post chain: exposure, bloom, tonemapping.**
**5.8 Render graph v1.** Passes declare reads/writes; automatic ordering and barriers; no aliasing. Acceptance: all existing passes ported; synchronization validation clean; a synthetic-graph unit test checks emitted barriers. Struggle: the most error-prone task in the project; give it extra review time. 🧑
**5.9 Visibility flags and view-model pass.** Acceptance: a test scene with arms-like mesh against a wall never clips (golden); shadows still cast by hidden-from-owner mesh.
**5.10 Debug views.**
🧑 **Gate after Phase 5:** compare against the glTF Sample Viewer; test on a real GPU; review render graph code.

### Phase 6: Editor

**6.1 Editor shell, docking, theme, project browser, templates.** Acceptance: screenshot tests of the default layout; create project from template works headless via a CLI command.
**6.2 Viewport with offscreen rendering and editor camera.**
**6.3 Hierarchy and inspector from reflection.** Acceptance: automated test edits a field through the inspector API and checks the component.
**6.4 Undo/redo command system.** Acceptance: property-based test: random sequence of edits then full undo returns the original serialized scene byte-for-byte. Do this before 6.5+.
**6.5 Gizmos and picking (ID buffer).** Acceptance: picking test with known screen positions.
**6.6 Asset browser with thumbnails.**
**6.7 Play-in-editor.** Acceptance: after Stop the scene serializes identically to before Play.
**6.8 Console, stats panel, project settings.**
🧑 **Gate:** use the editor for 30 minutes; write down usability problems.

### Phase 7: Gameplay foundations

**7.1 Input actions and contexts.** Config format, bindings, tests via input scripts.
**7.2 Debug drawing.**
**7.3 Jolt integration: world, bodies, layers.** Acceptance: deterministic scenario tests (box drop rest height, stack stability).
**7.4 Scene queries and surface types.** Acceptance: raycast tests with known geometry.
**7.5 Triggers and collision events.**
**7.6 Character controller (CharacterVirtual).** Acceptance: scenario tests with numeric assertions: stairs climbed, slope limit respected, jump height equals configured value, crouch can't stand under low ceiling. 🧑 feel tuning with a real mouse and keyboard.
**7.7 Camera rig: first-person, third-person, switching.** Acceptance: spring-arm collision test; switching preserves position; visibility flags flip.
**7.8 Animation: ozz cooking, sampling, blending, layers, state machine, events, GPU skinning.** Acceptance: test rig with known pose; joint matrices checked numerically; golden image of a skinned mesh. Struggle: coordinate conversions and bone order; give a tiny test model first.
**7.9 Audio: buses, 3D sounds, sound events, voice limits.** Acceptance: numeric mixer tests; 🧑 listen.
**7.10 Navigation: Recast/Detour build and queries.** Acceptance: path exists/doesn't in test levels.
**7.11 Crowd/agents following the character controller.**

### Phase 8: Lua and game modules

**8.1 LuaJIT + sol2 runtime, sandboxed libraries, protected calls.** Acceptance: script errors don't crash; file/OS access is unavailable (test).
**8.2 Script API from reflection; entity handles.** Acceptance: destroy-while-referenced test.
**8.3 Script components, events, coroutine sequences, hot reload.** Acceptance: scripted test of the alarm sequence with simulated time.
**8.4 Engine as shared library.** Acceptance: all targets run on Linux; Windows build verified in CI or 🧑. Struggle: export macros, static state duplication, allocator boundaries.
**8.5 Game module interface and loader; fps_game module.** Acceptance: module registers a component and a system that run in both editor and player; ABI/version mismatch is rejected cleanly.
**8.6 Lua annotation export for the language server.**

### Phase 9: Vertical slice

Game-specific tasks (weapons, enemies, UI, saves). Give them as normal feature tasks with the same template; use **scenario tests** (headless input scripts that play a scripted route and assert on state) as acceptance. 🧑 playtest after each.

**9.1 RmlUi integration and HUD.** **9.2 Settings menu on cvars.** **9.3 Save/load via reflection.** **9.4 Weapon (hitscan, recoil, impacts).** **9.5 Enemy AI (patrol, perceive, chase, shoot).** **9.6 Level and scripted events.** **9.7 First export (see 12.1).**

### Phase 10: Performance

For every task: *a human provides profile data from real hardware first.* The agent then proposes and implements changes against those numbers and reports before/after.

**10.1 Mega-buffers and GPU scene.** **10.2 GPU frustum culling + indirect draws.** Acceptance: results identical to CPU culling on test scenes (compare visible-instance sets). **10.3 Hi-Z occlusion culling.** Acceptance: no popping/false culling in a test fly-through (golden images vs no-occlusion render, tolerance). **10.4 LOD selection.** **10.5 Meshlets (+ fallback).** **10.6 Parallel command recording and render thread option.** TSan + validation. **10.7 Async transfer and streaming.** **10.8 Pipeline pre-creation and cache warm-up.** **10.9 Frame limiter and latency options.** 🧑 measure real latency.

### Phase 11: Advanced visuals

One feature per task, each with: toggle cvar, debug view, GPU timing in stats, quality preset hook, golden image. Order: motion vectors + jitter → TAA → FSR → clustered lights → decals → GPU particles → GTAO → reflection probes + SSR → baked GI → volumetric fog. 🧑 judge visual quality; agents tune poorly by numbers alone.

### Phase 12: Shipping

**12.1 Cook-for-release and pak archives (mount integration).** Acceptance: game runs from archive only, with source assets deleted.
**12.2 Export command** (CLI + editor button): assemble folder per Roadmap v2. Acceptance: run the exported folder in a clean container/VM; 🧑 on a clean Windows PC.
**12.3 Crash reporting and first-launch checks.** Acceptance: forced crash produces a dump with symbols resolved.
**12.4 Engine SDK packaging** (`include/`, `lib/`, CMake package, templates, docs). Acceptance: a fresh project outside the repo builds a game module via `find_package(MyEngine)`.

---

## Part 4: Prompts that work well with agents

- **Start of every task:** "Read AGENTS.md and docs/CONVENTIONS.md. Then read: <files>. Restate the goal and acceptance criteria in your own words before coding."
- **When stuck on a visual bug:** "Do not guess. Produce a screenshot of the failing case, a RenderDoc capture or readback of the intermediate image, and the validation output. Describe what you see, then form one hypothesis and test it."
- **Before finishing:** "List every acceptance command, run each, and paste the real output. List anything you could not verify and why."
- **If a task grows:** "Stop. Propose how to split this task into two or three smaller ones. Do not continue until I approve."
- **Review pass at phase end:** "Audit the repository against the dependency rules and the public API. List violations, unused abstractions, duplicated helpers, and TODOs. Do not fix; report."

## What you must keep for yourself

Choosing the game's feel, judging looks, hardware testing, performance profiling sessions, the architecture review at each phase gate, and deciding scope. An agent can write most of the code; it can't tell you whether the game is fun or whether the frame is pretty.