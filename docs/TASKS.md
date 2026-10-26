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
🧑 **Gate after Phase 2:** ✅ checked by hand 2026-10-22 (HUMAN_CHECKS 6c). Run on a real GPU, capture in RenderDoc, check validation incl. synchronization validation, note any driver differences.

### Phase 3: Assets and the cooker

**Read first for every Phase 3 task:** the roadmap chapter "Phase 3" (`docs/engine_roadmap_v2.pdf`, pp. 21–22) and decision 023 (module `asset`,
DirectXTex + own `.stok` texture payload, Sponza fetched not committed). Planned 2026-10-21: 3.3, 3.4 and 3.6 of the first draft were each split in two
(too big for one session), and 3.3b/3.4a add the renderer/GPU work the importers need (`MeshVertex` was position + colour only, `GpuFormat` had no BC formats).
Every task: Tracy zones, log category (`asset` / `cooker`), stats entries, ARCHITECTURE.md and the CONVENTIONS.md file-format table updated,
full `ctest --preset dev` and `check_deps`. Importer libraries (fastgltf, meshoptimizer, DirectXTex, stb_image decoding) link to `stok_cooker` only.

**3.1 GUIDs, `.meta` files, asset database.** ✅ done 2026-10-21 (decision 023; see ARCHITECTURE "Assets"; `scan` exits 1 on duplicate GUIDs, invalid metas and I/O errors, orphan and missing metas only warn) New module `asset` (in `tools/check_deps.py`: may include core, platform, gpu, render). `stok/asset/guid.hpp`
(128-bit, hex text, random, parse); `<file>.meta` JSON sidecar (guid, importer, settings, metaVersion); `AssetDatabase::scan("project://assets")`: GUID↔path,
type by extension, xxhash of source + settings. `stok_cooker scan --project P [--fix]` prints a JSON report (the cooker mounts `project://` writable; the player never
writes there). Adds xxhash; writes decision 023. Acceptance: rename/move keeps the GUID; a deleted source is reported as an orphan `.meta`; a copied file with its meta
is reported as a duplicate GUID (never re-assigned silently); a missing meta is created once with `--fix` and a second scan changes nothing; `scan` on sandbox exits 0.
**3.2 Cooked `.stok` format.** ✅ done 2026-10-21 (decision 023; engine bumped to 0.2.0, which also covers the `.meta` files of 3.1; the project files and tests that named 0.1.0 were updated; `needsCook` reads the whole cooked file for now) Fixed 64-byte header (magic, format version, asset type + type version, GUID, payload size, source+settings hash, importer version),
16-byte payload alignment, reader/writer in `asset`; cooked files at `cache://cooked/<guid>.stok`; `AssetDatabase::needsCook()` compares stored hashes and versions.
Engine minor version bump (CONVENTIONS "File formats"). Acceptance: round-trip tests; wrong magic, format or type version rejected with a message; every truncation
of a valid file rejected (loop over all lengths); the stale/up-to-date matrix is tested.
**3.3a Mesh importer (cooker).** ✅ done 2026-10-21 (tests `Model: ...`, ctest `cooker_cook`, `importer_link_check`; see ARCHITECTURE "Model importer") fastgltf + meshoptimizer. The engine vertex format is defined once (`stok/asset/mesh_format.hpp`: position, normal, uv, tangent,
float32; quantization later). Cooked model: meshes → submeshes (index range, material slot), flattened node instances (world matrices), AABB + sphere per mesh and
submesh, LOD chain (vertex cache / overdraw / fetch passes, `meshopt_simplify` with ratios from the meta). Missing tangents: zero + flag (generation is Phase 5).
Small glTF models go in `test_assets/` with their licences (THIRD_PARTY_NOTICES.md). Acceptance: triangle counts == glTF accessor counts, bounds == accessor min/max,
LOD triangle counts strictly decreasing and near the ratios, cooking twice gives byte-identical files, a ctest check fails if `stok_engine`/`stok_player` link an importer library.
**3.3b Renderer draws cooked meshes.** ✅ done 2026-10-21 (ctest `golden_models`; see ARCHITECTURE "Cooked meshes in the renderer"; the cube test counts changed from 720 to 1296 upload bytes, images unchanged) `MeshData` and `shaders/mesh.slang` move to the engine vertex format; submesh draws with a per-draw base-colour factor and
texture index (unlit); camera cvars `render.camera_position` / `render.camera_target`; a player debug cvar loads one cooked model synchronously by GUID; `render.debug_view=normals`.
Acceptance: all existing goldens pass unchanged; new goldens of a cooked box and a multi-node model (base colour and normals view).
**3.4a BC formats on the GPU.** ✅ done 2026-10-21 (tests `BC: ...`, `BC1: ...`, `BC4: ...`; see ARCHITECTURE "BC formats on the GPU") `GpuFormat` += BC1/BC3/BC4/BC5/BC6H/BC7 (sRGB/UNORM where they exist), block-aware sizes, `textureCompressionBC` in
`gpuRequiredFeatures()`, `createTexture` accepts a precomputed mip chain. Acceptance: hand-built BC1/BC4 blocks with known colours read back exactly; invalid sizes and
mip counts refused before Vulkan; zero validation errors.
**3.4b Texture importer (cooker).** ✅ done 2026-10-21 (tests `Texture ...`, `Cooked texture: ...`, ctest `cooker_cook`; see ARCHITECTURE "Texture importer"; glTF image sub-assets with their own GUIDs come with the materials in 3.5) Decode (stb_image) → mips (DirectXTex, good filter) → compress by meta `kind`: color = BC7 sRGB, normal = BC5, mask = BC4,
hdr = BC6H; payload is the raw mip chain. Images used by a glTF get their own GUIDs. Acceptance: decode-back error within a per-format tolerance (report PSNR / max
error); header format checked; GPU readback of a cooked texture matches the source within tolerance; cook time of one 2048² BC7 texture reported.
**3.5 Materials and glTF material conversion.** ✅ done 2026-10-21 (tests `Material: ...`, `Guid::derive: ...`, `Material import: ...`, ctest `cooker_cook`, `golden_models` with `cutout_front`/`cutout_back`; see ARCHITECTURE "Materials", decision 024) `.mat` JSON (shader, baseColorFactor, alphaMode opaque/mask/blend, alphaCutoff, doubleSided, texture GUIDs for
baseColor/normal/metallicRoughness/occlusion/emissive), cooked like the others; glTF import emits materials as sub-assets with GUIDs derived from (model GUID, index).
The renderer uses base colour, alpha mask (discard) and double-sided (pipeline variants); PBR is Phase 5. Acceptance: `.mat` round-trip; GUIDs stable across re-import;
golden of a committed alpha-cutout model.
**3.6a Runtime asset manager (synchronous).** ✅ done 2026-10-21 (tests `AssetManager: ...`; ARCHITECTURE "Asset manager") `AssetManager`: `load(Guid)` → typed handle with refcount (RAII reference), states queued/loading/ready/failed,
fallbacks (checker texture, cube, default material, generated in code) while not ready or failed, unload at refcount 0 through `destroyMesh/destroyTexture`.
Stats per state and type, GPU bytes per asset type. Acceptance: unknown GUID → failed + fallback + one warning; refcount/unload tests; stale handles harmless; `gpu.leaks == 0`.
**3.6b Async loading.** ✅ done 2026-10-21 (tests `AssetManager async: ...`; ARCHITECTURE "Async loading", decision 025) File read and payload validation on the job system; GPU uploads on the main thread with a per-frame budget (cvar); a frame never waits on a load.
Acceptance: seeded stress test (≥ 10,000 random load/unload operations) ends in the same state threaded and with `jobs.single_threaded=true`; repeated 30 times in
`dev` and under ASan. TSan: 🧑/CI (decision 007).
**3.7 Hot reload.** ✅ done 2026-10-21 (ctest `hot_reload`, tests `AssetManager reload: ...`; ARCHITECTURE "Hot reload") Polling watcher on `project://assets` (cvars `asset.hot_reload`, `asset.watch_interval_ms`; dev builds) → runs `stok_cooker cook --only <guid>`
as a subprocess → reloads into the same handle, old GPU resource retired. Acceptance: an end-to-end python test changes a source PNG while the player runs, waits for
the "reloaded" log line (no sleeps as synchronisation), screenshot before differs from after; a broken source keeps the old asset and logs an error.
**3.8 Load the Sponza test scene.** ✅ done 2026-10-21 (ctest `golden_sponza`, label `slow`, skipped with exit 77 when the data is missing; ARCHITECTURE "Sponza test scene"; cook 212 s, load about 0.85 s for the whole player run; the shader bug it exposed also changed the `multi_node` and `cutout` goldens) `tools/fetch_test_assets.py` downloads Sponza (KhronosGroup/glTF-Sample-Assets, pinned commit, SHA-256) into gitignored
`test_assets/external/`. Acceptance: cook time and load time from cooked data reported (roadmap target: about a second); golden from a fixed camera (unlit base colour +
alpha mask, with tolerance); the test is skipped with a clear message when the data is missing. 🧑 compare to the glTF Sample Viewer; check BC formats in RenderDoc.
**3.9 Fly camera in the player (added 2026-10-21 at the user's request, so the sandbox is not just a picture).** ✅ done 2026-10-21 (ctest `fly_camera`; ARCHITECTURE "Fly camera")
Player-only (`player/src/fly_camera.{hpp,cpp}`, no engine API): right mouse button + mouse to look, WASD, E/Q up/down, Shift 4x, wheel scales the speed, gamepad sticks;
cvars `camera.fly_speed`, `camera.look_sensitivity`; drives the debug model camera or the test scene camera. Replaced by entity cameras (Phase 4) and the editor
camera (6.2). Acceptance: scripted input with `--fixed-dt` moves exact distances (W 10 frames = 3 m, Shift 4x, wheel 1.25x, diagonals not faster), mouse look only
with the right button, pitch clamped; without input every existing golden is unchanged. 🧑 feel with a real mouse and keyboard.
🧑 **Gate after Phase 3:** ✅ checked by hand 2026-10-22 (HUMAN_CHECKS 6d). Hot reload by hand in a real window (save a PNG from an image editor), RenderDoc format check, review of the `asset` module API.

#### Phase 3 report (finished 2026-10-21)

All of 3.1–3.8 pass their acceptance commands. Final runs on the finished tree: `ctest --preset dev` 351 tests, `debug` (ASan) 351 with 2 skipped
(`golden_sponza`, `hot_reload`, see below), `release` 349 with 1 skipped (`hot_reload`; two assert-only cases are compiled out). The first full run found
3 stale pipeline-count checks (the double-sided mesh pipeline of 3.5 makes 4) and the two skips were added. After the fix, the pipeline, Sponza and hot
reload tests were rerun in all three presets: 8 of 8 passed or were skipped in each. `check_deps`: "OK: 139 files checked, no dependency violations".
`ctest --preset debug -R "AssetManager async" --repeat until-fail:30`: 4 of 4 tests passed, 30 times each, under ASan. Acceptance evidence:
3.1 rename keeps the GUID, orphan/duplicate/missing-meta cases reported; 3.2 every truncation of a valid `.stok` rejected; 3.3a triangle counts and bounds equal the
glTF accessors, byte-identical recook; 3.4b PSNR / max error per format, one 2048² BC7 texture cook time reported; 3.5 `.mat` round trip, stable sub-asset
GUIDs, cut-out golden; 3.6a/b refcount, fallbacks, stale handles, 10,000-operation seeded stress equal threaded and single-threaded; 3.7 `hot_reload` passed
10 runs in a row in `dev`; 3.8 Sponza: cook 212 s (70 assets, nearly all BC7 compression), load in 0.85 s for the whole player run (start, device, load,
3 frames, exit), 103 draws / 262,267 triangles per frame, 25 materials, zero validation messages, zero leaks, two goldens.

**Deviations from the plan (and why)**
- **Bug found by Sponza, fixed in `shaders/mesh.slang`:** Slang gives `SV_VertexID` the D3D meaning (`gl_VertexIndex - BaseVertex`), so every submesh after the
  first read the wrong vertices. The 3.3b/3.5 goldens `multi_node_*` and `cutout_*` had the bug baked in. They were regenerated and checked by eye
  (box goldens unchanged). The tiny test models were too small to show it clearly.
- **`golden_sponza` is skipped in `debug`:** the unoptimized cooker needs more than 15 minutes for 69 BC7 textures. **`hot_reload` is skipped outside `dev`:**
  hot reload is compiled only with `STOK_DEVELOPMENT`. Both skip with exit code 77 and a message, so ctest shows them as skipped, not passed.
- **Sponza cook time is 3.5 minutes**, not "about a second". The roadmap's second is the load time from cooked data, which is met. Textures are cooked
  one after another; cooking in parallel is not in the plan.
- **Added beyond the plan, as test aids:** cvars `render.debug_texture` and `asset.exit_after_reloads`, `tools/test_assets_manifest.json` (hashes kept
  outside the script, with `--update-manifest` for maintainers).

**Decisions** (docs/decisions/): 023 asset pipeline (module `asset`, `.meta`/`.stok`, DirectXTex, Sponza fetched), 024 material sub-assets and derived GUIDs,
025 async loading (decode on jobs, upload on the main thread under a byte budget).

**Known issues / open items**
- **🧑 Phase 3 gate:** hot reload by hand in a real window, Sponza next to the glTF Sample Viewer, BC7 formats in RenderDoc, review of the `asset` API.
  Steps: `docs/HUMAN_CHECKS.md` 6d.
- TSan for the async loader was never run (MSVC has none, decision 007).
- The debug-build player is the only path never run against Sponza (its cooker is too slow); the dev/release player and the ASan asset tests cover the code.
- Only the base colour texture of a material is loaded at runtime; normal/metallic-roughness/occlusion/emissive are cooked but unused until PBR (Phase 5).
- The 🧑 Phase 2 gate (RenderDoc capture, synchronization validation) is still open as well.

### Phase 4: Scene, entities, reflection

**Read first for every Phase 4 task:** the roadmap chapter "Phase 4" (`docs/engine_roadmap_v2.pdf`, pp. 23–25) and decisions 026 (module `scene` stays
core-only, new module `runtime` glues scene to render/asset; EnTT is a public dependency) and 027 (own reflection registry, not entt::meta). Planned 2026-10-21:
4.3 and 4.5 of the first draft were each split in two; `Guid` moves from `asset` to `core` (scenes need it). Every task: Tracy zones, log category (`scene` /
`runtime`), stats, ARCHITECTURE.md and CONVENTIONS.md updated, full `ctest --preset dev` and `check_deps`. While the user works on this PC nothing opens a window
(all runs `--headless`); window checks go to the gate.

**4.1 ✅ World, EnTT, stage schedule.** EnTT in vcpkg.json (read the installed headers first), `Guid` moved to `stok/core/guid.hpp`, `runtime` row in `tools/check_deps.py`
and CLAUDE.md rule 6. `stok/scene/world.hpp`: `World` owns the `entt::registry`; stages PreSimulation, Physics, PostSimulation (fixed tick) and Presentation,
Extraction (every frame); systems added by name in an explicit order; Tracy zone per stage and per system, stats per stage. The player owns a World and runs it
from its loop. Acceptance: tests record the call order; fixed stages run exactly `step.ticks` times and frame stages once per frame; entity counts in stats.
**4.2 ✅ Transform and hierarchy.** `Name`, `IdComponent` (GUID), `Transform` (position, quaternion, scale), `WorldTransform` (world + previous), `Hierarchy`, tags `Static`
and `TransformDirty`. `setParent(child, parent, keepWorld)` refuses cycles; destroying a parent destroys its children; the update runs top-down over dirty branches only,
copies `previous` at each fixed tick and skips static entities. Acceptance: nested transforms numerically right; re-parenting with and without keepWorld; an unchanged
frame recomputes nothing; moving a parent updates exactly its subtree; 100k-entity benchmark (slow) reported.
**4.3a ✅ Render list.** In `render` only: `RenderList` (camera with previous viewProjection, draws with world + previous matrix and visibility flags owner-only /
hidden-from-owner / shadow-only / casts-shadow, lights stored for Phase 5) replaces the mesh part of `RenderView`. Acceptance: every existing golden unchanged;
no scene header reachable from render (`check_deps`).
**4.3b ✅ `runtime` module and extraction.** Components `MeshRenderer` (model GUID, flags), `Camera`, `Light`; `stok/runtime/`: MeshRenderer GUIDs resolved to `ModelRef`s
through the `AssetManager`, the Extraction stage builds the `RenderList` with matrices interpolated by `alpha` (`parallelFor`). The player's debug model and camera
become entities; the fly camera drives the camera entity. Acceptance: `golden_models`, `golden_sponza`, `fly_camera` unchanged; a parent/child golden; interpolation test
(alpha 0 / 0.5 / 1).
**4.4 ✅ Reflection registry.** `stok/scene/reflection.hpp`: `registerComponent<T>("Name").field("x", &T::x).range(0, 10)...`; closed field-type set
(bool, int, float, vec3, quat, colour, string, Guid, entity reference, enum); attributes display name, tooltip, range, step, hidden, read-only, asset type.
Acceptance: names, fields, types, ranges queryable; duplicate names and unsupported types refused with a message; get/set a field on a live entity through the registry.
**4.5a Scene serialization (JSON). ✅** Driven only by reflection (decision 028: format/version header, entities sorted by GUID, deterministic output, unknown components
kept verbatim); entity references saved as GUIDs. Player `--scene PATH`, else the project's `startScene`; the sandbox gets `scenes/main.scene` and a CC0 model.
Acceptance: save → load → structural equality incl. hierarchy and references; a second save is byte-identical; unknown components survive; broken files fail with
file, entity and field in the message.
**4.5b Prefabs and the "done when" run. ✅** `.prefab` (same format, one root), instantiate as a copy with fresh GUIDs and remapped internal references. Acceptance: a test
builds a scene in code and saves it, a new player process loads, renders and re-saves it: files byte-identical, screenshot equal to the golden.
**4.6 Event bus. ✅** In `core` (physics, audio and script depend on core only): typed publish/subscribe with RAII subscriptions, immediate and queued (flushed between
stages); the World publishes `EntityDestroyed`. Acceptance: delivery order, unsubscribe during dispatch, queued events arrive at the stage boundary and not before.
**4.7 Game-defined component test. ✅** `projects/fps_game/code/` builds a static library registering `fps_game.Health`; a test saves a scene with it, and the plain player
(without the library) loads and re-saves that scene with the component unchanged (prepares Phase 8).
#### Phase 4 report (finished 2026-10-21)

All of 4.1–4.7 pass their acceptance commands. Final runs on the finished tree: `ctest --preset dev` 404 of 404 passed, `debug` (ASan) 404 with 2 skipped
(`golden_sponza`, `hot_reload`, as in Phase 3), `release` 402 with 1 skipped (`hot_reload`). `check_deps`: "OK: 164 files checked, no dependency violations"
in all three. Roadmap "done when": a scene built in code is saved, a new player process loads, renders and re-saves it with byte-identical files and a
golden screenshot (`scene_roundtrip`); moving a parent moves its children and unchanged frames recompute nothing (transform and runtime tests); the renderer
draws only from the render list; `fps_game.Health` from the game project appears in saved scenes and survives the plain player.

**Deviations from the plan (and why)**
- The sandbox got `assets/crate.gltf` (a hand-written box) instead of a copy from `test_assets`; `cooker_scan`, `cooker_cook` and `hot_reload` had to be adapted
  to the new sandbox content, and the player skips the start scene when `render.debug_texture` is set.
- Added beyond the plan: player option `--save-scene PATH` (needed by the round-trip test); a reference to an entity that is not saved is written as null
  (found by the prefab test).
- Prefabs have no nesting or per-instance overrides (later).

**Decisions:** 026 scene/runtime layering, 027 own reflection registry, 028 scene file format.

**Known issues / open items**
- **🧑 Phase 4 gate:** steps in `docs/HUMAN_CHECKS.md` 6e (windowed sandbox scene, file format and public API review, interpolation by eye).
  Nothing in Phase 4 was run in a visible window; all runs were headless.
- The Phase 2 and Phase 3 gates are still open.

🧑 **Gate after Phase 4:** ✅ checked by hand 2026-10-22 (HUMAN_CHECKS 6e). Open the sandbox scene in a real window and fly around; review the public `scene`/`runtime` API and the scene file format (the editor builds on them).

### Phase 5: Lighting, materials, render graph

**Read first for every Phase 5 task:** the roadmap chapter "Phase 5" (`docs/engine_roadmap_v2.pdf`, pp. 26-28; text via `pdftotext -layout`), and the Phase 5 plan decisions (2026-10-21): the render graph comes early (after PBR and the depth pre-pass) so shadows, IBL,
post and the view-model pass are written once as graph passes; the old goldens stay byte-identical through the unlit debug view `render.debug_view=base_color`
and lit goldens are added next to them; the environment is a procedural sky plus a fetched CC0 HDRI (test skips with 77 without it); PBR is checked against a CPU
reference of the same BRDF plus a golden. Every task: Tracy zones, log category `render`, stats, docs, zero validation messages, `check_deps`, full `ctest`.
**5.1 Material buffer and per-draw data.** ✅ done 2026-10-21 (decision 030; ARCHITECTURE "Materials and per-draw data"; dev `ctest` 408/408, `check_deps` OK; deviations: no black fallback texture yet, Blend draws as Opaque and `base_color` equals `none` until 5.2) `MaterialGpu` storage buffer (factors, 5 bindless texture slots), per-frame per-draw storage buffer, push constants shrink;
`AssetManager` loads all 5 material textures (fallbacks: flat normal, white, black); `MeshDraw::material`; new `render.debug_view=base_color` (today's unlit output).
Material types stay few and known up front (opaque, alpha mask, blend, emissive as a factor). Acceptance: all existing goldens byte-identical through `base_color`; stats `render.materials`, `render.materialBufferBytes`; 10,000-op material churn without leaks; the GPU pass timer cap of 8 (decision 021) is raised so every pass of this phase shows `gpu.pass.<name>.us`.
**5.2 Light buffer and PBR shading.** ✅ done 2026-10-22 (decision 031; ARCHITECTURE "Lights and PBR shading"; dev fast `ctest` 406/406, `golden_sponza` passes, `check_deps` OK; deviations: tangents are Lengyel-style, not MikkTSpace; no IBL, so fully metallic surfaces are dark until 5.7; the player supplies a default sun until light entities exist) Light storage buffer (directional/point/spot), `shaders/pbr.slang` + `shaders/lib/brdf.slang` (GGX, Smith, Schlick, Lambert,
normal maps, occlusion, emissive), `render.test_scene=spheres` (7x7 metal x roughness). Lights in physical units. Also: opaque draws sorted by pipeline then front to back, blend draws back to front (a transparent test scene). Acceptance: CPU reference of the BRDF on ~20 sample pixels vs `readLastHdrCapture`
(1%); golden `spheres_256x256.png`; the glTF NormalTangentTest model (fetched like Sponza) renders with correct normal-map orientation (golden, green channel convention); sRGB test (0.5 linear albedo reads back as the predicted byte); stat `render.lights.shaded`.
**5.3 Depth pre-pass.** ✅ done 2026-10-22 (decision 032; ARCHITECTURE "Depth pre-pass and overdraw counter"; dev fast `ctest` 409/409, `golden_sponza` passes, `check_deps` OK; Sponza 230,400 vs 978,735 lit fragments, 0 pixels differ; deviations: the overdraw stat shows two frames late (per-slot readback), the lit shader has two entry points because `[earlydepthstencil]` + discard writes depth for discarded texels, 12 pipelines now) Depth-only pass (mask materials discard), main pass EQUAL without depth write; overdraw counter (`render.overdraw`). Acceptance: goldens
pixel-identical with and without `render.depth_prepass`; `render.overdraw.fragments` lower with it on; `gpu.pass.depth_prepass.us`.
**5.4a GPU-layer prerequisites.** ✅ done 2026-10-22 (decision 033; ARCHITECTURE "GPU layer additions"; dev fast `ctest` 416/416, `golden_sponza` passes, `check_deps` OK; deviations: no public view/dispatch API yet, the Impl functions plus `gpu_probe.hpp` workloads serve the renderer and the tests; three more required device features) Compute pipelines and dispatch, image arrays and cube images, per-mip/per-layer views, storage images, comparison sampler, depth
bias, extra formats. Acceptance: real-GPU unit tests (compute fills buffer and image read back exact, cube written per face and sampled, depth-bias shift).
**5.4b Render graph v1 (two sessions).** ✅ done 2026-10-22 (decision 029; ARCHITECTURE "Render graph"; dev fast `ctest` 430/430 normally and with `STOK_SYNC_VALIDATION=1` (zero hazards), `check_deps` OK, goldens unchanged; deviation: no transient pool yet, it arrives with the first pass that needs one (5.5); 🧑 review of render_graph.cpp and the renderer port still open) `render_graph.*` private to render: declared reads/writes, culling, ordering, exact barriers, cached transients, no aliasing;
all existing passes ported. Acceptance: all goldens unchanged; synthetic-graph unit test of the emitted barriers (about 10 graphs, cycles refused); ctest with
synchronization validation (`gpu.sync_validation`) reports zero hazards; stats `render.graph.passes/.barriers/.transients/.culled`; decision 029. Struggle: the most
error-prone task in the project; give it extra review time. 🧑
**5.5 Cascaded shadow maps.** ✅ done 2026-10-22 (decision 034; ARCHITECTURE "Cascaded shadow maps"; 🧑 acne/peter-panning look still open) 4 stabilised cascades, bias cvars, PCF, shadow-only draws honoured. Acceptance: goldens; **shimmer test** (sub-texel camera moves, shadow
edge pixels change <= tolerance); stats `render.shadow.draws`, `gpu.pass.shadow.us`. 🧑 look for acne/peter-panning.
**5.6 Spot and point shadows in an atlas.** ✅ done 2026-10-22 (decision 035; ARCHITECTURE "Spot and point shadows"; static-geometry caching not done, noted as open; 🧑 look of cube-face seams still open) One D32 atlas, spot = 1 tile, point = 6, priority by screen size, budget cvar. Acceptance: golden with a spot and a point light;
atlas debug view; `render.shadow.atlas_dropped`. Static-geometry shadow caching for local lights (re-render only when something moves in range) only if the budget needs it; otherwise noted as open.
**5.7 Sky and IBL precompute (compute).** ✅ done 2026-10-22 (decision 036; ARCHITECTURE "Sky and image-based lighting"; furnace deviation 0.0005, BRDF LUT within 0.013 of the CPU; HDRI is Poly Haven Venice Sunset 1k) Procedural sky cube, optional equirect HDRI (`render.environment`), irradiance, prefiltered specular mips, BRDF LUT, recomputed
only on change (`render.ibl.recomputes`); a CC0 HDRI joins `tools/fetch_test_assets.py`. Acceptance: **furnace test** (white sphere in a white environment within 2%,
every roughness, metallic 0 and 1); BRDF LUT vs CPU; goldens spheres+sky and spheres+HDRI (skipped without the file).
**5.8 Post chain: exposure, bloom, tonemapping.** ✅ done 2026-10-22 (decision 037; ARCHITECTURE "Post chain"; curves within 1/255 of the CPU, auto exposure converges to 2% of the target, bloom energy -0.1%; lit goldens re-shot once, `base_color` goldens unchanged) Manual EV and auto exposure (luminance histogram), bloom chain, tonemapper (`render.tonemap`), replaces the blit.
Acceptance: curves vs CPU values; auto exposure converges; bloom energy check; `base_color` goldens unchanged; lit goldens re-shot once.
**5.9 Visibility flags and view-model pass.** ✅ done 2026-10-22 (decision 038; ARCHITECTURE "View-model pass"; goldens `viewmodel` and `hidden_owner`, `owner_tests`) Owner concept in `RenderView`/draws, view-model pass with its own FOV and depth range, runtime mapping of `MeshRenderer`
flags. The view-model pass keeps correct previous-frame matrices (motion vectors, for TAA in Phase 11), uses the scene lighting and receives shadows. Acceptance: an arms-like mesh against a wall never clips (golden); a hidden-from-owner mesh still casts its shadow (golden + `render.shadow.draws`).
**5.10 Debug views.** ✅ done 2026-10-22 (decision 039; ARCHITECTURE "Debug views"; 14 goldens `spheres_debug_*`, all 15 views validation-clean on the spheres and Sponza, 8 of 8 passes timed) One `render.debug_view` list (base_color, normals, roughness, metallic, ao, emissive, cascades in colour, shadow atlas, overdraw, light count, wireframe, lighting only, IBL only,
depth); overlay dropdown. Acceptance: every view renders with zero validation messages on spheres and Sponza; one golden per view on the spheres; every pass of the frame shows its GPU time in the stats (roadmap done-when); a synthetic pass added to the graph in a test needs no hand-written barrier (roadmap done-when).
🧑 **Gate after Phase 5:** ✅ checked by hand 2026-10-22 (HUMAN_CHECKS 6f). Compare against the glTF Sample Viewer (Sponza, MetalRoughSpheres, same HDRI); acne/peter-panning and shimmer by eye; a RenderDoc capture; synchronization validation in a window; review render graph code.

### Phase 6: Editor

**6.1 Editor shell, docking, theme, project browser, templates.** ✅ done 2026-10-22 (decisions 040 and 041; ARCHITECTURE "The editor"; goldens `editor_layout` and `editor_browser`, test `editor_smoke`, doctests `Ui input: ...`; deviations: the viewport is an empty panel and the render target does not follow a window resize until 6.2, only the `empty` template exists (first- and third-person need Phase 7), no DPI scaling, shortcuts, icons or native file dialogs, the panels are empty frames; 🧑 windowed check 6g in HUMAN_CHECKS still open) Acceptance: screenshot tests of the default layout; create project from template works headless via a CLI command.
**6.2 Viewport with offscreen rendering and editor camera.** ✅ done 2026-10-22 (decision 042; ARCHITECTURE "The editor"; golden `editor_viewport`, `editor_smoke` scripted flight, doctests `Editor camera: ...` and `Camera: a view-projection in a rectangle ...`; deviations: no separate offscreen target, the scene is rendered window-sized and fitted into the panel rectangle; an empty scene shows only the clear colour; no grid, no gizmos, no focus key) Acceptance (set by this task, the roadmap gives none): the viewport shows the scene fitted into its panel (golden); camera math tested numerically; scripted mouse and keys fly the camera end to end headless.
**6.3 Hierarchy and inspector from reflection.** ✅ done 2026-10-22 (ARCHITECTURE "The editor"; golden `editor_inspector`, `editor_smoke` click on a hierarchy row, doctests `Scene editing: ...`; deviations: edits are not undoable until 6.4, no multi-selection, no renaming in the hierarchy, GUID fields are text until the asset browser in 6.6) Acceptance: automated test edits a field through the inspector API and checks the component.
**6.4 Undo/redo command system.** ✅ done 2026-10-22 (ARCHITECTURE "The editor"; doctests `Undo: ...` incl. 25 seeds x 60 random edits, every step walked back and forward; deviation: structural edits store the scene text before and after instead of per-kind inverse commands, so they cost a scene save each) Acceptance: property-based test: random sequence of edits then full undo returns the original serialized scene byte-for-byte. Do this before 6.5+.
**6.5 Gizmos and picking (ID buffer).** ✅ done 2026-10-22 (decision 043, ARCHITECTURE "The editor"; doctests `Entity id view: ...` on the GPU and `Gizmo: ...`, `editor_smoke` clicks the cube at a known pixel, the sky, and drags the red handle; golden `editor_gizmo`; deviation: the id view is a second offscreen frame on click, not a permanent id attachment) Acceptance: picking test with known screen positions.
**6.6 Asset browser with thumbnails.** ✅ done 2026-10-22 (ARCHITECTURE "The editor"; doctests `Asset filter: ...`, `editor_smoke` cooks a project with two textures and a model and checks the panel against golden `editor_assets`; deviations: only textures get real thumbnails, models and materials a typed tile; drag and drop onto inspector GUID fields instead of a picker window)
**6.7 Play-in-editor.** ✅ done 2026-10-22 (decision 044; doctest `Play: ...`, `editor_smoke` plays, drags the cube and stops, stat `editor.play.stop_identical`; deviations: the tick rate is the default 60, not the project cvar; game modules are not loaded in the editor, so only engine systems run) Acceptance: after Stop the scene serializes identically to before Play.
**6.8 Console, stats panel, project settings.** ✅ done 2026-10-22 (decision 045; doctests `Console filter: ...`, `Log history: ...`, `Project: saving ...`; `editor_smoke` checks; deviations: the cvar tab edits the Runtime layer only (no save to a user config), no command line input in the Console, the stats tab shows counters and frame times but no per-pass GPU graph, Info log lines are hidden by default in headless runs so goldens stay reproducible)
🧑 **Gate:** use the editor for 30 minutes; write down usability problems.

### Phase 7: Gameplay foundations

**7.1 Input actions and contexts.** ✅ done 2026-10-22 (decision 046; ARCHITECTURE "Input actions"; doctests `Actions: ...`; deviations: no runtime rebinding or saved overrides, no chords, not wired into the player yet) Config format, bindings, tests via input scripts.
**7.2 Debug drawing.** ✅ done 2026-10-22 (decision 047; ARCHITECTURE "Debug drawing"; doctests `DebugDraw: ...`, `DebugLines: ...`; deviations: no cvars yet, no text or filled shapes, lines are tone mapped with the scene, not wired into the player or editor yet)
**7.3 Jolt integration: world, bodies, layers.** ✅ done 2026-10-22 (decision 048; ARCHITECTURE "Physics world"; doctests `Physics: ...`; deviations: box/sphere/capsule only, not yet connected to ECS components or the runtime tick, no cvars) Acceptance: deterministic scenario tests (box drop rest height, stack stability).
**7.4 Scene queries and surface types.** ✅ done 2026-10-22 (decision 049; ARCHITECTURE "Physics queries and surfaces"; doctests `Physics: ...`; deviations: surface per body only, no mesh/per-triangle surfaces, no cvars) Acceptance: raycast tests with known geometry.
**7.5 Triggers and collision events.** ✅ done 2026-10-22 (decision 050; ARCHITECTURE "Triggers and contact events"; doctests `Physics: ...`; deviations: Begin/End only, no stay events or impulses, not yet ECS components)
**7.6 Character controller (CharacterVirtual).** ✅ done 2026-10-22 (decision 051; ARCHITECTURE "Character controller"; doctests `Character: ...`; deviations: instant horizontal velocity, no pushing of dynamic bodies, no ECS component or input wiring; 🧑 feel tuning still open) Acceptance: scenario tests with numeric assertions: stairs climbed, slope limit respected, jump height equals configured value, crouch can't stand under low ceiling. 🧑 feel tuning with a real mouse and keyboard.
**7.7 Camera rig: first-person, third-person, switching.** ✅ done 2026-10-22 (decision 052; ARCHITECTURE "Camera rig"; doctests `CameraRig: ...`, `Camera: the spring arm ...`; deviations: pure rig in core, no ECS components or glue yet, no blend/smoothing) Acceptance: spring-arm collision test; switching preserves position; visibility flags flip.
**7.8 Animation: ozz cooking, sampling, blending, layers, state machine, events, GPU skinning.** Acceptance: test rig with known pose; joint matrices checked numerically; golden image of a skinned mesh. Struggle: coordinate conversions and bone order; give a tiny test model first. *(7.8a done: own runtime, skeleton/clip/blend/layers/animator with numeric tests, decision 053. 7.8b done: glTF skins and animations cooked into the model asset, joint matrices checked numerically on `skinned_arm.glb`, decision 054. 7.8c done: compute skinning pre-pass, decision 055, golden `skinned_320x180.png`, tests/render/skinning_tests.cpp.)*
**7.9 Audio: buses, 3D sounds, sound events, voice limits. ✅** Acceptance: numeric mixer tests; 🧑 listen. *(Done: software mixer in `stok/audio`, SDL output in platform, `--audio-demo`, 21 numeric test cases plus `audio_demo`, decision 056; the listening check is HUMAN_CHECKS 7b.)*
**7.10 Navigation: Recast/Detour build and queries. ✅** Acceptance: path exists/doesn't in test levels. *(Done 2026-10-22: `stok/nav`, decision 057, ARCHITECTURE "Navigation", 13 `Nav: ...` doctests; deviations: solo tile, one agent size, no off-mesh links or dynamic obstacles.)*
**7.11 Crowd/agents following the character controller. ✅** *(Done 2026-10-22: `NavCrowd` in `stok/nav`, decision 058, ARCHITECTURE "Crowd", 10 `Crowd: ...` doctests driving real `PhysicsWorld` characters; deviations: separation only, no local obstacle avoidance or formations.)*

### Phase 8: Lua and game modules

Plan: decision 059 (no Lua for now; replaces the roadmap's Lua tasks). Done when: a door and an alarm sequence run from the fps_game module plus data
files; editing a data file or rebuilding the module changes the behaviour in the running player/editor within a second without losing state; the engine
builds as a shared library and the module uses only public headers (the gameplay façade and reflection).

**8.1 Engine as shared library ✅** *(Done 2026-10-23: decision 060, `STOK_API` everywhere, imgui overlay port, allocation hook, 6 `SharedEngine: ...` doctests against `stok_probe_module`; all three presets build, fast ctest passes except the 4 tests broken by the stray `projects/sandbox/assets/models/`.)*  `STOK_API` becomes dllexport/dllimport; global state (cvars, logging, EnTT type ids, Tracy, ImGui context) has one owner. Acceptance: every target and test builds and runs with `stok_engine` as a DLL in all three presets, zero validation errors; a test proves an EnTT component type and a cvar are the same object seen from the engine and from a second DLL. Linux run is 🧑/CI. Struggle: export macros, static state duplication, allocator boundaries.
**8.2 Game module interface and loader; fps_game module ✅** *(Done 2026-10-23: decision 061, `stok/game/game_module.hpp`, `fps_game.dll`, player and editor load it; 5 `GameModule: ...` doctests, `game_module_smoke`, a check in `editor_smoke`.)*  Tiny C entry point (API version, engine version, build config) and `register`/`shutdown`; the project file names the module; editor and player load it. Acceptance: module registers a component and a system that run in both editor and player; ABI/version/config mismatch is rejected cleanly with a message.
**8.3 Module hot reload ✅** *(Done 2026-10-23: decision 062, `GameModuleHost`, player `game.hot_reload`; 4 `GameModuleHost: ...` doctests, `game_module_reload_smoke`; reload of fps_game about 25 ms; the editor loads its module once.)*  Engine owns all state; on a changed module file: stop module systems, save module components through reflection, remove them, unload, load a shadow copy, register, restore. Acceptance: a test swaps two prebuilt module builds mid-run and the entity state survives; a failed load keeps the old module running; reload under a second (excluding compile).
**8.4 Reflection for data ✅** *(Done 2026-10-23: decision 063, `stok/scene/data_reflection.hpp`, 7 `DataReflection: ...` doctests.)*  Plain (non-component) structs, lists and nested structs in the `TypeRegistry`, JSON read/write for them, unregister (for reload). Acceptance: round-trip tests; errors name file and field path.
**8.5 Data-driven content with a watcher ✅** *(Done 2026-10-23: decision 064, `stok/game/data_store.hpp`, 8 `DataStore: ...` doctests, `data_reload_smoke`; fps_game has `tuning.json` and `spawn_table.json`; trigger volumes with actions come with the facade in 8.6.)*  JSON definitions (tuning tables, spawn tables, trigger volumes with actions) loaded through reflection, reloaded on change. Acceptance: editing a tuning file changes a running value within a second; a broken file keeps the last good data and reports file and field.
**8.6 Gameplay façade ✅** *(Done 2026-10-23: decision 065, `stok/game/gameplay.hpp`, 9 `Gameplay: ...` doctests, `door_alarm_scenario`, check_deps rule for `projects/fps_game`; fps_game has `Door`, `Trigger`, `Mover` and `alarm.json`. Known limit: the player connects neither physics nor audio to the façade yet, so raycast and sound backends are unconnected there.)*  Free functions over handles in `stok/game/` (spawn/destroy/find, transform, raycast, sounds, events, timers): the only engine surface fps_game uses, and the future binding source. Acceptance: the door and the alarm sequence run from fps_game plus data files (scenario test with `--fixed-dt`); check_deps limits fps_game to the façade, core and reflection headers.

### Phase 9: Vertical slice

Plan: decision 066. The Phase 7 systems are not wired into the player yet, so 9.1-9.4 put them into the world first; the game features follow. fps_game uses only the gameplay façade (decision 065), which grows per task. Acceptance is **scenario tests** (headless player, `--input-script`, `--fixed-dt`, assertions on the saved scene and stats) plus goldens for visuals. User decisions: CC0 art packs fetched like Sponza, RmlUi, a folder export (no `.stokpak`; that stays 12.1), a short 3-5 minute slice first. Done when (roadmap): a friend installs the export and finishes the level without help; it runs at the target frame rate on min-spec; a prioritized problem list for Phases 10-12 exists. 🧑 playtest after the game tasks.

**9.0 Plan docs and CC0 assets ✅** *(Done 2026-10-23: KayKit Dungeon Remastered (29 files), KayKit Skeletons (`Skeleton_Minion.glb`, 41 joints, 95 clips incl. idle/walk/run/shoot/hit/death), Kenney Starter Kit FPS (blaster, 9 `.ogg` sounds, sprites, Lilita One OFL font), each pinned to a commit in `tools/test_assets_manifest.json`; ctest `cc0_assets` cooks all 37 and loads a wall, the enemy and the blaster headless with zero validation messages. Note: the sounds are Ogg Vorbis, the mixer decodes only WAV, so 9.3 adds an Ogg decoder.)*  This list and decision 066; `tools/fetch_test_assets.py` fetches a small CC0 set (rigged enemy with idle/walk/run/shoot/die clips, a gun, a modular level kit, a few sounds, an OFL/CC0 UI font) with sources and licenses recorded. Acceptance: fetch and cook run; the models load headless.
**9.1 Physics in the world. ✅ (decision 067, ctest `physics_world_scenario`; `transform_snapshot` order left as is, no collider offset)** Components `RigidBody` and `Collider` (reflected); a `runtime` system creates/destroys bodies, steps `PhysicsWorld` in `Stage::Physics`, syncs poses, publishes trigger enter/leave as `GameEvent`s; `transform_snapshot` runs first in PreSimulation; the player owns the physics world and connects the façade raycast. Acceptance: scenario with a dropped box at rest height, a module raycast hitting a scene collider, trigger events reaching a module handler; stats `physics.bodies/.steps`.
**9.2 Input actions, player character, camera rig.** ✅ (decision 068, ctest `player_character_scenario`; the camera component is named `PlayerCamera`, movement is engine-side in `PlayerRuntime`, no fps_game movement system, no gamepad Look/Move yet) `project://config/input.json` loaded into `ActionMap`, per-tick `ActionState` in the world; components `CharacterController` and `CameraRig` (first/third person, owner flags); the fly camera stays as the fallback when a scene has no rig; cvars `input.mouse_sensitivity`, `input.invert_y`, `camera.fov`; façade input functions; fps_game player movement. Acceptance: an input-script route (walk, strafe, jump onto a step, crouch under a ledge) with numeric end state; FOV changes the world camera but not the view model.
**9.3 Audio in the player.** ✅ (decision 069, ctest `audio_runtime_scenario`; the table is `project://sounds/sounds.json`, Ogg decoded with stb_vorbis, no music/ambience playback yet, footstep/alarm sounds are Kenney placeholders) Mixer always (device output only when not headless, `--audio-dump` for any run), façade sound backend over the sound table, listener on the camera, volume cvars per bus, footsteps by surface type. Acceptance: dumped audio of a scenario has sound at the scripted times; a bus at volume 0 is silent; stat `audio.voices`.
**9.4 Animation in the world.** ✅ (decision 070, ctest `AnimationRuntime*`, `anim_events_scenario`, `golden_enemy_pose`; the editor's debug-model path does not animate) `Animator` component and a system that fills the skin matrices of the render list; anim events become `GameEvent`s; façade `setAnimParam`. Acceptance: golden of the fetched enemy in a known pose; joint matrices checked through the component path; an anim event reaches a module handler.
**9.5 RmlUi integration and HUD.** ✅ (decision 071, ctest `UiRuntime*`, `golden_hud`) `rmlui` in vcpkg.json; render and system interfaces on our GPU layer as a graph pass after tonemapping; fonts via the VFS; input; documents in `project://ui` reload on change; façade UI functions; HUD with crosshair, health, ammo, objective. Acceptance: HUD golden with known values; a value set by fps_game changes the pixels; zero validation errors; stats `ui.documents/.draws`, `gpu.pass.ui_rml.us`. May split (integration, HUD).
**9.6 Settings and menus.** ✅ (decision 072, ctest `menu_scenario`, `golden_menu`, doctests `Window:`/`Actions:`/`UiRuntime:`) Fullscreen and window size cvars, render resolution follows the window; settings menu over cvars (sensitivity, invert, FOV, display mode, resolution, vsync, volumes, key rebinding saved to `user://input.json`) writing the User layer to `user://user.cfg`; main, pause and end menus. Acceptance: a scripted-mouse scenario changes sensitivity and a binding, a second run reads them back; goldens of the main and settings menus.
**9.7 Save/load via reflection.** ✅ (decision 073, ctest `save_scenario`, doctests `SaveGame:`) `user://saves/<slot>.save` with a versioned header, player state, progress and the components of saved entities; migration hook for older versions, newer or broken files refused; checkpoints. Acceptance: save at a checkpoint, a new process loads the same state; an old version migrates; a broken file is refused and the game keeps running.
**9.8 Weapon.** ✅ (decision 074, ctest `weapon_scenario`) Hitscan, fire rate, recoil (cvar scale), spread, reload, ammo, damage; view-model mesh with fire/reload animation; same-tick feedback (hit marker, impact sound by surface, a small impact effect; decals and particles are Phase 11); `data/weapon.json`. Acceptance: scenario against a dummy at a known distance checks hits, damage, ammo, reload time, recoil recovery, impact sounds.
**9.9 Enemy AI.** ✅ (decision 075, ctest `enemy_scenario`; the navmesh is rebuilt in memory, not cached on disk) Navmesh from static colliders at level load (cached); enemies are character + crowd agent + animator; patrol, perceive (view cone + line of sight, hearing shots), chase or take cover, shoot back, die. Acceptance: deterministic scenarios for each behaviour. May split (navigation glue, decisions).
**9.10 Level, scripted events, objective.** ✅ (decision 076, ctest `level_scenario`; the level is generated by `tools/make_fps_level.py`) A short level from the CC0 kit with an ambush at the alarm, objective steps, checkpoints, end and death screens; `scenes/main_menu.scene` and the level in `projects/fps_game/scenes`. Acceptance: a scripted playthrough from the main menu to the end screen finishes headless with the expected events and stats; screenshots for the 🧑 review.
**9.11 First export (folder) ✅.** `stok_cooker export --project P --out DIR` (release player, DLLs, module, engine_assets, cooked data, project data/ui/config/scenes, a launch config so the exe needs no arguments). Acceptance: the exported folder, run from a temp directory, reaches no repo path and completes the playthrough; 🧑 run on another PC.
🧑 **Gate after Phase 9:** play the export in a window, let a friend play without help, write the prioritized problem list for Phases 10-12.

### Phase 10: Performance

Plan: decision 078. Baseline (2026-10-24, release export, RTX 3060 Ti, `level.scene` at 1080p): GPU 28.4 ms/frame, of which the lit scene pass is 27.7 ms; it scales with pixels and not with lights or shadows (suspect: per-pixel copies of `SceneGpu`/`DrawGpu`/`LightGpu` in `pbr.slang`); CPU ~2 ms; no frustum culling. User decisions: the full roadmap list, the shader fix and a measurement harness in front, target "as fast as we can get", perf tooling built into engine and editor; the Phase 9 playtest runs in parallel. Every task reports before/after numbers from the 10.0 benchmark (median of 3, release, headless) and keeps the old path behind a cvar with a golden or set comparison until the phase ends. No TSan with MSVC: threading tasks use ASan, validation and repeated runs.

**10.0 Perf harness and tooling ✅ (decision 079).** Core `PerfRecorder` (ring buffer of per-frame CPU/GPU/pass timings, draws, triangles; p50/p95/p99/max as `perf.*` in `--stats`); cvar `perf.overlay` (in-game graph + pass table, player and play mode); player `--benchmark NAME` reading `engine://bench/*.json` (scene, camera path or input script, frames, resolution, warmup) and writing a bench file; benchmarks `level`, `sponza`, `stress_draws`; editor Performance panel (live graph, pass table, "Run benchmark" against the saved baseline); `tools/perf_compare.py`. Acceptance: baselines in `tests/perf/baseline_3060ti/`; overlay golden with frozen numbers; ctest `perf_smoke`; editor_smoke covers the panel. May split (recorder/benchmark, overlay/panel).
**10.0 report (2026-10-24).** Engine: `PerfRecorder`, `perf.*` stats, cvars `perf.overlay` / `perf.overlay_freeze`, `--benchmark NAME` / `--bench-out`, benchmarks `stress_draws` (100x100 cubes, 20k draws) and `level`; tools `perf_run.py`, `perf_compare.py`; editor Performance panel (`--perf-panel`). Baselines (release, 3060 Ti, 1080p, median of 3): `stress_draws` cpu 23.3 ms, gpu 23.9 ms (scene 22.6); `level` cpu 28.5 ms, gpu 29.1 ms (scene 28.2). Deviations: no `sponza` benchmark, panel opened by `--perf-panel`, the Run benchmark button has no automated test (see decision 079).
**10.1 Pixel-shader cost ✅ (decision 080).** Confirm the cause with a minimal experiment and numbers first; then read scene/draw/light fields by reference, move the shadow matrices to their own buffers, audit the other mesh shaders. Acceptance: all goldens unchanged; `gpu.pass.scene` for `level` at 1080p before/after; zero validation errors.
**10.1 report (2026-10-24).** Fix: scene, draw, material and light data are read through pointers instead of per-fragment struct copies (pbr, depth, mesh, shadow, mesh_common). `level` 1080p release: scene pass 28.20 -> 0.28 ms, GPU 29.1 -> 1.16 ms, CPU 28.5 -> 0.52 ms; `stress_draws`: GPU 23.9 -> 1.9 ms. Goldens unchanged. Shadow matrices were not moved into separate buffers (no gain left). Baselines updated, the old ones are in `tests/perf/history/`.
**10.2 Mega-buffers and GPU scene ✅ (decision 081).** One vertex/index arena, a persistent instance buffer updated by dirty ranges, stable material buffer; cvar `render.gpu_scene`. Acceptance: goldens identical on/off; per-frame upload only for changed instances (stat); `stress_draws` CPU record time before/after.
**10.2 report (2026-10-24).** Instance table with dirty-range updates (static scene uploads 0 bytes, a moved instance 192 bytes per frame slot; stats `render.instances.total/updated/uploadedBytes`), MVP computed in the shader, vertices and indices of all meshes in a shared arena (`render.meshArena.*`), index buffer bound once per chunk. `stress_draws` release: CPU p50 3.515 -> 2.767 ms, GPU 1.911 -> 1.740 ms; `level` unchanged. Goldens identical with `render.gpu_scene` on and off (test `GpuScene:`). Not done: separate material buffer, defragmentation (see decision). Baseline `stress_draws` updated, previous in `tests/perf/history/`.
**10.3b report (2026-10-24).** GPU culling: compute pass `cull` + `vkCmdDrawIndexedIndirectCount` per bucket (decision 083), cvar `render.gpu_cull`. `stress_draws` release: CPU p50 2.321 -> 0.538 ms, GPU p50 1.622 -> 1.033 ms; `level` unchanged (GPU 1.16 -> 1.20 ms). Test `GpuScene: GPU culling ...` (sweep, identical image and visible sets, validation clean). Baseline `stress_draws.json` updated.

**10.3a CPU frustum culling ✅ (decision 082):** `render.cull`, stats `render.visible/.culled`; `stress_draws` draws 20000 -> 14941, CPU 2.77 -> 2.32 ms. Test `GpuScene: frustum culling`.
**10.3 Frustum culling, GPU culling, indirect draws ✅ (10.3a decision 082, 10.3b decision 083).** CPU frustum culling with cooked bounds first (reference), then compute culling into `vkCmdDrawIndexedIndirectCount` per pipeline bucket, shadow views included. Acceptance: visible-instance sets identical CPU vs GPU over the benchmark camera paths; `render.visible/.culled`; before/after.
**10.4 Hi-Z occlusion culling ✅ (decision 084).** Depth pyramid, two-phase occlusion, cvar. Acceptance: fly-through goldens vs no-occlusion within tolerance (no popping/false culling); occluded count in stats; `occluder_city` benchmark before/after.
**10.4 report (2026-10-24).** Depth pyramid + two-phase occlusion (`cull`/`depth_prepass`/`hiz`/`cull_occlude`/`depth_prepass2`), cvar `render.occlusion`, stats `render.occlusion.*`. Release, median of 3, occlusion off -> on: `occluder_city` GPU 1.058 -> 1.050 ms (pre-pass 0.072 -> 0.029, scene 0.161 -> 0.114, pyramid +0.074); `stress_draws` 1.018 -> 1.100 ms (nothing hidden); `level` 1.20 -> 1.26 ms, triangles 49003 -> 21152. Test `GpuScene: occlusion culling ...` (identical images over a sweep, validation clean). Deviation: the benefit is small because the frame is ~1 ms on this GPU; the pyramid costs 0.07 ms where nothing is hidden. New baseline `occluder_city.json`, others updated.
**10.5 LOD selection ✅ (decision 085).** Cooker LODs (meshoptimizer simplify, error stored), runtime pick by screen-space error, cvars `render.lod_bias/.lod_force`. Acceptance: distant goldens within tolerance of LOD0; triangles before/after.
**10.5 report (2026-10-24).** The cooker already stored LODs; now the colour pass picks a level per draw by screen-space error (cvars `render.lod_bias`, `render.lod_force`, stats `render.lod.*`), in the CPU path and the GPU cull source. `lod_field` (1600 spheres, 3 levels) release: GPU p50 4.60 -> 1.21 ms; `level` and Sponza indoors unchanged (level 0 everywhere, golden_sponza identical). Test `GpuScene: level of detail ...`. Not done: hysteresis, LODs for shadows and skinned meshes, a Sponza far view. New baseline `lod_field.json`.
**10.6 Meshlets (+ fallback) ✅ (decision 086, opt-in: no gain on the benchmark scenes; identical images, fallback tested).** Meshlets (built by the engine at first draw, not cooked) with cone/bounds culling in a task/mesh shader path (`VK_EXT_mesh_shader`), fallback to 10.3; cvar `render.meshlets`. Acceptance: goldens on/off within tolerance; forced fallback tested; before/after.
**10.7 Parallel command recording and render-thread option — closed without code (decision 087: 4 draw calls and a 0.7 ms CPU frame leave nothing to parallelise; render thread needs a resource command queue first).** Secondary command buffers per pass bucket on the jobs system; cvar `render.thread` (render one frame behind, double-buffered render list). Acceptance: goldens and scenarios pass with both; ASan + validation clean; 20 repeated scenario runs green; CPU frame before/after. May split.
**10.8 Async transfer and streaming — closed without code (decision 088: 15 ms of uploads and 11 MB of textures in the level; nothing to stream).** Transfer queue uploads with timeline semaphores; texture mip streaming under `asset.stream_budget_mb`. Acceptance: load time and first-frame hitch before/after on `sponza`; golden after streaming settles; synchronization validation clean.
**10.9 Pipeline pre-creation and cache warm-up ✅ (decision 089: pipelines were already all created at startup from a persisted cache; stat `render.pipelines.createdInFrame` = 0 in the `level` benchmark and in a test).** All material pipeline variants created at load on workers; export ships a warmed pipeline cache. Acceptance: `render.pipelines.createdInFrame` 0 during the `level` benchmark; cold-start first/max frame before/after.
**10.10 Frame limiter and latency options ✅ partly (decision 090: `render.max_fps` built and tested; frames_in_flight, low_latency, menu entries and the latency estimate not built).** Cvars `render.max_fps`, `render.frames_in_flight`, `render.low_latency` (present wait / low-latency extensions when present), settings menu entries, input-to-present estimate in the overlay. Acceptance: limiter p95 within 0.5 ms of target headless; menu golden. 🧑 measure real latency.
🧑 **Gate after Phase 10:** play the export with `perf.overlay` on, judge smoothness; optionally run the benchmark on a second PC for min-spec numbers.

### Phase 11: Advanced visuals

One feature per task, each with: toggle cvar, debug view, GPU timing in stats, quality preset hook, golden image. Order: motion vectors + jitter → TAA → FSR → clustered lights → decals → GPU particles → GTAO → reflection probes + SSR → baked GI → volumetric fog. 🧑 judge visual quality; agents tune poorly by numbers alone.

Plan: decision 091. User decisions (2026-10-25): FSR 1 (RCAS sharpening, EASU when TAA is off) on top of our own TAA, which also upscales; baked GI as **lightmaps**; the engine default preset is `high` (goldens that change are regenerated and the before/after pictures kept for the 🧑 gate); commits on `main`. Rules for every task: a toggle cvar (the old path stays when it is off), a `render.debug_view` entry, its own graph pass (`gpu.pass.<name>.us`), a row in the quality preset table, a golden, and before/after from `tools/perf_run.py level` (release, 1080p, median of 3) against `tests/perf/baseline_3060ti`. Budget: `level` GPU p50 near 1-2 ms at 1080p with the `high` preset (today 1.28 ms); a feature that costs more than it shows is off in `high` and on in `ultra`. New features reach the player, the benchmarks and the export; the editor viewport keeps its own settings.

**11.0 Plan and quality presets ✅ (decision 091; doctests `Quality: ...`, `CVar: the preset layer ...`; ctest dev fast 746/750, the 4 known failures).** This plan, decision 091; cvar layer `Preset` below `Engine` (so every config file and `--set` overrides a preset value); `stok/render/quality.hpp`: `render.quality` (low/medium/high/ultra, saved, default high), a table of cvar values per level, `applyQualityPreset`; the player applies it at start; the existing knobs (shadow map size, PCF, atlas budget, anisotropy, bloom) form the first rows with `high` = today's defaults. Acceptance: cvar layer tests (preset below engine, saveFile ignores it); `--set render.quality=low` changes the rows and `--set render.shadow.pcf=2` still wins; the goldens are unchanged; stat `render.quality`.
**11.1 Motion vectors and jitter ✅ (decision 092; doctests `Motion: ...`; golden `motion_velocity_320x180`).** The scene pass writes a velocity target (RG16F, unjittered current minus previous clip position) for every draw (skinned draws follow `previousModel`, the sky the camera rotation); Halton(2,3) sub-pixel jitter of the projection when a consumer asks for it; cvars `render.motion_vectors`, `render.jitter`; debug view `velocity`. Acceptance: a static camera gives zero velocity, a known camera and object motion give the expected pixel offsets (readback test); golden of the velocity view of test scene `motion`; zero validation errors; before/after.
**11.2 TAA ✅ (decision 093; doctests `Taa: ...`; goldens `taa_320x180`, `taa_rejection_320x180`).** Compute pass `taa` between `scene` and `post`: reprojection with the nearest velocity of a 3x3, Catmull-Rom history, YCoCg variance clipping, history reset on cuts; cvar `render.taa`, debug view `taa_rejection`. Acceptance: a static scene converges to the supersampled reference within tolerance (test); golden of test scene `taa` (thin geometry) after N frames with `--fixed-dt`; no ghosting trail behind a moving object beyond N pixels (readback test); before/after.
**11.1 report (2026-10-26).** Deviation from the plan text: velocity is not an extra target of the lit pass (no G-buffer; it would touch every lit pipeline) but compute pass `velocity` (depth reprojection with one matrix) plus graphics pass `velocity_objects` for the draws that move (decision 092). `MeshDraw::previousModel` left as the identity now means "did not move". Cvars `render.motion_vectors`, `render.jitter` (both off on their own; TAA turns them on), debug view `velocity`, passes `gpu.pass.velocity/velocity_objects/velocity_view.us`, stats `render.motion.*`, `render.jitter.*`. Release, 1080p, `level`, median of 3, off -> on: GPU p50 1.278 -> 1.328 ms, CPU p50 0.629 -> 0.676 ms. Committed together with 11.2 (the edits are interleaved).
**11.2 report (2026-10-26).** Compute pass `taa` (3x3 nearest-depth motion, Catmull-Rom history, YCoCg variance clip, luminance-weighted blend, explicit fp16 rounding: the storage write truncates and a flat picture lost one ulp per frame), two ping-pong histories read directly by the post chain (3 post inputs, no copy). Cvars `render.taa` (default on; preset `low` off), `render.taa.weight`; debug view `taa_rejection`; stats `render.taa.*`, pass `gpu.pass.taa.us`. Release, 1080p, `level`, median of 3, off -> on: GPU p50 1.267 -> 1.550 ms (taa 0.22, velocity 0.04, velocity_objects 0.01), CPU p50 0.623 -> 0.903 ms (not explained; the CPU does no extra work per draw beyond the moving-draw list, possibly a wait), draws 81 -> 117 (velocity_objects). Kept on by default: it removes the crawling of thin geometry and is the base of 11.3. Goldens regenerated with TAA on (13 files); the old ones are in `docs/visual_gate/phase11/before_taa/`. Pipelines 37 -> 39, render targets 13 -> 16, images 15 -> 18 in the tests. ctest dev fast: 754/759; failures golden_models, scene_player, scene_roundtrip, hot_reload (known) and player_smoke under `-j6` (cook + max_fps timing; passes alone). check_deps OK. Open: the TAA pass costs 0.22 ms at 1080p, a groupshared 3x3 cache could halve it.
**11.3 report (2026-10-26).** `render.scale` (0.5-1; presets low 0.67, medium 0.77, high/ultra 1) renders hdr, depth, Hi-Z, velocity and the scene at the internal size (`Impl::applyScale` recreates the target on a change); with TAA `taa.slang` reconstructs the output from the jittered 3x3 input pixels (jitter phases 16 / scale^2, 16..64), without TAA compute pass `easu` (FSR 1 EASU port, `shaders/fsr.slang`, MIT text at the top) feeds the post chain as input 3. RCAS (`render.sharpness`, -1 = auto 0.9 when scaled) draws after the tonemap through a UNORM view of the target. Debug view `render_scale`. Stats `render.scale.*`, `render.fsr.*`, passes `easu/render_scale/rcas`. Release, 1080p, `level`, median of 3, scale 1 -> 0.67 (TAA on): GPU p50 1.558 -> 1.348 ms (scene 0.293 -> 0.141, taa 0.219 -> 0.187, depth_prepass 0.048 -> 0.027, hiz 0.082 -> 0.048, velocity 0.040 -> 0.020; RCAS and EASU are not in the perf table), CPU p50 0.909 -> 0.695 ms; scale 1 is unchanged from 11.2 (1.550). Pipelines 39 -> 42, shader modules 17 -> 18, pipeline cache warm hits 21 -> 22; images and render targets unchanged (Fsr images are lazy). ctest dev fast: 757/762; failures golden_models, scene_player, scene_roundtrip, hot_reload (known) and player_smoke under `-j6` (max_fps timing; passes alone). check_deps OK. Scale 1 is bit-identical to 11.2: the goldens `taa_320x180` and `taa_rejection_320x180` had been generated before the fp16 rounding fix of 11.2 and passed only within tolerance (HEAD and 11.3 give the same picture, checked with tolerance 0); both were regenerated. New goldens `taa_scale067_320x180`, `easu_scale067_320x180`, `render_scale_view_320x180`. Implemented by a Sonnet 5.5 subagent, verified by the lead.
**11.3 Render scale and FSR 1 ✅ (decision 094; doctests `RenderScale: ...`; goldens `taa_scale067_320x180`, `easu_scale067_320x180`, `render_scale_view_320x180`).** `render.scale` (0.5-1): the scene renders smaller, TAA upscales to the output (TAAU), without TAA FSR 1 EASU upscales; RCAS sharpening after tonemapping (`render.sharpness`); UI at full size; FidelityFX FSR 1 (MIT) ported to Slang with its license. Debug view `render_scale` (checker of the internal pixels). Acceptance: goldens at scale 1 unchanged, golden at 0.67; `level` before/after at scale 1 and 0.67.
**11.4 Clustered lights.** Compute pass `light_clusters`: a froxel grid (16x9x24, log depth) of light index lists; `pbr.slang` loops only the lights of its cluster; `MAX_SHADED_LIGHTS` grows; cvar `render.clustered`, debug view `clusters`; new benchmark `many_lights`. Acceptance: images identical within tolerance on/off (spheres, local_shadows, level); `many_lights` before/after; stats `render.clusters.*`.
**11.5 Decals.** Box-projected decals in the cluster lists, applied in the lit shader (base colour, normal, roughness with fade by angle and distance), a pool with oldest-first reuse; `Decal` component, runtime extraction, façade `spawnDecal`; fps_game bullet impacts leave decals; cvar `render.decals`, debug view `decals`. Acceptance: golden of test scene `decals`; weapon scenario leaves N decals (stats); before/after.
**11.6 GPU particles.** Compute emit/simulate with a free list, indirect billboard draw after the opaque scene with soft depth fade (alpha and additive); emitters in `project://particles/*.json` (DataStore reload); `ParticleEmitter` component, façade `spawnEffect`; fps_game muzzle flash and impact sparks; cvar `render.particles`, debug view `particles` (overdraw). Acceptance: deterministic golden with `--fixed-dt`; alive count stat matches the emitter maths; before/after.
**11.7 GTAO.** Half-resolution ground-truth AO from depth (normals reconstructed), spatial denoise, applied to the ambient and IBL term; cvar `render.gtao`, `.radius`, `.intensity`; debug view `gtao`. Acceptance: golden of test scene `gtao`; flat open ground stays white (test); before/after.
**11.8a Reflection probes.** Box probes (component `ReflectionProbe`) baked at load by rendering cube faces with the lit renderer and prefiltered like the IBL, parallax-corrected and blended in the lit shader by influence box; cvar `render.reflection_probes`, debug view `reflections`. Acceptance: golden of test scene `probes`; bake count and time stats; before/after.
**11.8b SSR.** Hi-Z ray march against depth with the normal and roughness the scene pass writes (MRT), previous frame colour, fallback to probes/IBL, resolved by TAA; cvar `render.ssr`, debug view `ssr`. Acceptance: golden of test scene `ssr` (mirror floor); before/after.
**11.9a Lightmap UVs.** Cooker: a second UV set from xatlas (pinned in vcpkg.json) for static models, cooked model version bump; `MeshRenderer::lightmap` index and scale/offset. Acceptance: charts without overlap (test), cooked model round-trip, goldens unchanged.
**11.9b Lightmap baker.** A GPU baker (ray queries, VK_KHR_ray_query, refused cleanly without it) run headless (`stok_player --bake-lightmaps`), path-traced direct + indirect from the scene lights and sky, denoised, written as BC6H textures into the project with the scene. Acceptance: bake of test scene `gi_box` (Cornell box) matches a reference within tolerance; deterministic with a seed; bake time stat.
**11.9c Lightmaps at runtime.** The lit shader takes the indirect diffuse of static draws from the lightmap; dynamic draws keep IBL; cvar `render.lightmaps`, debug view `lightmap`. Acceptance: golden of `gi_box` and the level; before/after.
**11.10 Volumetric fog.** Froxel volume (160x90x64): density (height fog + fog volumes), in-scattering of the sun with the cascades and of the cluster lights, temporal reprojection, front-to-back integration applied in the lit and sky shaders; cvars `render.fog.*`, debug view `fog`. Acceptance: golden of test scene `fog`; zero density = image unchanged; before/after.
**11.11 Phase end.** Quality preset in the settings menu (golden), the phase report with a frame-time table per preset, and a visual-quality gate in docs/HUMAN_CHECKS.md.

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