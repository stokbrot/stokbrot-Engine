# Architecture

What exists **today** (Phase 2 in progress: Tasks 2.1 to 2.8 done). Planned structure lives in `docs/engine_roadmap_v2.pdf`; this page is
updated whenever structure changes (CLAUDE.md rule 10). Naming and style: [CONVENTIONS.md](CONVENTIONS.md).

## Repository layout

```
CMakeLists.txt  CMakePresets.json  vcpkg.json  THIRD_PARTY_NOTICES.md  CLAUDE.md
cmake/             StokTargetDefaults.cmake (warnings, ASan), StokShaders.cmake (Slang -> SPIR-V)
engine/
  include/stok/    PUBLIC API: core/  (export, version, log, assert, crash, profile, cvar, vfs, memory, handle, jobs,
                   frame_clock, frame_stats, project, image), asset/ (guid, asset_database, cooked_asset), platform/ (window, input, input_script, input_trace), gpu/ (gpu_device, gpu_resources) and render/ (renderer, camera, test_scene)
  src/             private implementation, mirrors include/ without the stok/ prefix
editor/            stok_editor program: shell, project browser, templates (see "The editor" below)
templates/         project templates (`empty`): copied to build/<preset>/bin/templates, used by the editor (Task 6.1, decision 041)
player/            stok_player program: the observability harness (see below)
cooker/            stok_cooker program: `scan` (Task 3.1), `cook` and the importers (`stok_importers`, Task 3.3a)
shaders/           engine-owned Slang shaders (top-level *.slang are compiled by the build)
projects/
  sandbox/         sandbox.stokproj: test project for engine features
  fps_game/        fps_game.stokproj: the game, treated as an external project
samples/
  hello_triangle/  pre-engine GLFW triangle; standalone, does not link the engine (decision 003)
tests/             doctest unit tests (core/, gpu/, render/), player_smoke.py, golden/ (golden images, stok_golden_compare, golden_check.py)
tools/             check_deps.py (dependency check)
docs/              this page, CONVENTIONS, ENVIRONMENT, TASKS, agent_task_pack, decisions/
```

`engine_assets/` (engine-owned data: `config/engine.cfg`) is copied next to the executables by the build.
Not there yet (created by their tasks): `.cache/`, modules other than `core`, `platform`, `gpu`, `render` and `asset`.

## Targets and what links what

| Target | Kind | Links | Notes |
|---|---|---|---|
| `stok_engine` (`stok::engine`) | shared library (DLL; static with `-DSTOK_SHARED_ENGINE=OFF`, decision 060) | nlohmann_json, spdlog, enkiTS, SDL3, volk, vk-bootstrap, VMA, stb, xxHash (PRIVATE); GLM (PUBLIC: `glm::mat4` is in `camera.hpp`); Tracy client (PUBLIC, only if `STOK_TRACY`) | `include/` is the only PUBLIC include dir; `src/` is PRIVATE. `STOK_API` is dllexport inside the engine and dllimport outside (Task 8.1); `stok_probe_module` (tests) is a second DLL that proves the state is shared. Dear ImGui is a DLL too (vcpkg overlay port `vcpkg-overlay/imgui`), so there is one ImGui context per process. |
| `stok_player` | executable | `stok::engine` | depends on `stok_shaders` |
| `stok_editor` | executable | `stok::engine` (and through it Dear ImGui with docking) | depends on `stok_shaders`, `stok_engine_assets`, `stok_templates` |
| `fps_game` | module (DLL) | `fps_game_components`, `stok::engine` | the game module (Task 8.2, decision 061): loaded by the player and the editor, lands in `build/<preset>/bin` |
| `stok_cooker` | executable | `stok::engine` | importer libraries (fastgltf, meshoptimizer, DirectXTex) will link here and nowhere else (decision 023) |
| `stok_tests` | executable | `stok::engine`, doctest, nlohmann_json | one ctest entry per test case |
| `stok_shaders` | custom target (ALL) | | compiles `shaders/*.slang` |
| `stok_engine_assets` | custom target (ALL) | | copies `engine_assets/` to `build/<preset>/bin/engine_assets` |
| `stok_templates` | custom target (ALL) | | copies `templates/` to `build/<preset>/bin/templates` |
| `stok_golden_compare` | executable (test tool) | `stok::engine` | compares two PNGs; see "Rendering and golden images" |
| `check_deps` | custom target | | runs `tools/check_deps.py` |
| `hello_triangle` | executable (sample) | GLFW, GLM, Vulkan | off in the `release` preset |

All own targets get `stok_target_defaults()`: `/W4 /WX /permissive- /Zc:__cplusplus /utf-8`, plus ASan when
`STOK_ASAN=ON`. The sample is exempt from `/WX`.

## Module dependencies

Allowed direction (CLAUDE.md rule 6): `core -> platform -> gpu -> render`; `scene`, `physics`, `audio`, `nav`, `anim`,
`script` depend on `core` only; the renderer never includes scene/ECS headers; editor and player depend on
everything and nothing depends on them. `asset` (decision 023) may use `core`, `platform`, `gpu` and `render`, and only editor, player and cooker use it. `core`, `platform`, `gpu`, `render` and `asset` exist so far.

**The single source of truth is the `ALLOWED` table in `tools/check_deps.py`**, run by the `check_deps` target
and by ctest. It also rejects public headers that include private ones, and editor/player/cooker/projects/tests
that include anything but `stok/...` headers. A new module directory is an error until it is added to the table.

## Build, presets and output

| Preset | Build type | Purpose |
|---|---|---|
| `debug` | Debug + AddressSanitizer, Tracy off | bug hunting; copies the ASan runtime DLL next to each exe; STL container annotations off (vk-bootstrap is a non-ASan static lib, decision 013) |
| `dev` | RelWithDebInfo, `STOK_DEVELOPMENT=ON`, Tracy on | daily build; judge performance only here |
| `release` | Release, samples off, `STOK_TRACY=OFF` | what players get: no Tracy DLL, zones compile to nothing |

Presets use Ninja + MSVC + the VS-bundled vcpkg (`$VCPKG_ROOT`), so run them from a VS 2022 developer shell
(decision 004). Output goes to `build/<preset>/bin/` (executables, `engine_assets/` incl. `engine_assets/shaders/*.spv`). Commands:

```
cmake --preset dev && cmake --build --preset dev
ctest --preset dev                                    # all tests
cmake --build --preset dev --target check_deps        # dependency check only
```

**Shader step:** every top-level `shaders/*.slang` is compiled by `slangc` (`-target spirv -profile spirv_1_6
-warnings-as-errors all`) to `build/<preset>/bin/engine_assets/shaders/<name>.spv` (the player mounts `engine_assets` as `engine://`, so code loads `engine://shaders/<name>.spv`). Entry points are declared in the shader with
`[shader("...")]`. Imports are tracked through a depfile, so editing an imported module rebuilds its users. Put
shared modules in a subfolder (`shaders/lib/`) so they are not compiled as shaders themselves.

## Tests (ctest entries)

| Entry | What |
|---|---|
| `check_deps`, `check_deps_self_test` | the dependency check on the repository, and its 30 built-in cases |
| `cooker_cook` | `tests/cooker_cook.py`: `stok_cooker cook` on a temporary copy of the sandbox plus the test models (report, exit codes, cooked headers, second run skips, `--force`, `--only`) |
| `importer_link_check` | `tests/importer_link_check.py`: fails when `stok_engine` / `stok_player` link an importer library |
| `scene_player`, `scene_roundtrip` | `tests/scene_player.py` (the player loads the sandbox start scene, `--scene`, broken files) and `tests/scene_roundtrip.py` (a scene built in code is saved, loaded, rendered and re-saved by new player processes: byte-identical files, golden screenshot) |
| `cooker_scan` | `tests/cooker_scan.py`: `stok_cooker scan` on a temporary copy of the sandbox project (JSON on stdout, exit codes, `--fix`, rename, orphan, duplicate GUID, invalid meta) |
| `EventBus: ...` (9, in `tests/core/event_bus_tests.cpp`), `FrameStats: ...` (6), `Project: ...` (11), `Log: ...` (11), `Assert: ...` (7), `CVar: ...` (25), `Vfs: ...` (15), `Memory: ...` (20; 18 in release, where two assert-only cases are compiled out), `Handle: ...` (14, incl. a seeded 200,000-step model test), `Jobs: ...` (17), `FrameClock: ...` (14), `Window: ...` (12, headless, with synthetic SDL events), `Input: ...` (17), `InputScript: ...` (8), `InputTrace: ...` (4), `SDL input: ...` (8, incl. all 97 keys and a virtual gamepad), `GpuDevice: ...` (9), `GpuResources: ...` (10) and `GpuFrames: ...` (8, one more is `(slow)`: 10,000 frames), all on the real GPU, `Renderer: ...` (6, on the real GPU), `Camera: ...` (7, matrix maths, no GPU), `Depth: ...` (4, depth buffer, draw-order independence, culling and the axis convention scene on the real GPU), `Pipeline: ...` (6, shaders, pipeline builder and cache on the real GPU), `GpuSwapchain: ...` (10, hidden Vulkan windows on the real GPU: resize stress, minimize/restore, present modes; one more is `(slow)`: 3000 frames of random resizes), `Image: ...` (5), `Guid: ...` (4), `AssetDb: ...` (10) and `Cooked: ...` (10), all without a GPU, in temporary folders |
| `golden_models` | `tests/golden/model_golden.py`: cooks `test_assets/models` into a temporary sandbox copy, shoots the box and the multi-node model in the base colour and normals views, compares with the committed goldens, and checks that an uncooked `render.debug_model` exits 1 |
| `golden_clear_color` | `tests/golden/golden_check.py`: `player --screenshot` of a known clear colour, the test triangle (cold and warm pipeline cache), the test cube and the three Task 2.8 scenes (`overlap_a`, `overlap_b`, `convention`), decoded and checked pixel by pixel, then `stok_golden_compare` against the committed golden image, plus the tool's mismatch, tolerance, size and error exit codes |
| `jobs_benchmark_quick` | `stok_jobs_benchmark --quick`: a fast pass that checks threaded results against a plain loop (the real benchmark is run by hand) | doctest unit tests, one entry per test case |
| `editor_smoke` | `tests/editor_smoke.py` (Task 6.1): the real editor, headless: exit codes, `--list-templates` / `--new-project` (names, existing folder, unknown template), the player opens the new project and re-saves its scene byte for byte, golden screenshots of the project browser (`editor_browser_1280x720.png`) and of the default window layout (`editor_layout_1280x720.png`), the saved layout is loaded on the next run, `--reset-layout`, the recent projects list, zero validation messages |
| `Ui input: ...` (2, in `tests/render/ui_tests.cpp`) | a pointer move, a click inside one frame, a key, Ctrl and typed text reach ImGui through `RenderView::uiInput` (real GPU) |
| `player_smoke` | runs the real player: exit codes, stats file, `--project`, `--log` / `--log-level`, cvar layers (`--set`, project.cfg, `user://user.cfg`, `--save-config`), `user://` paths, default user folder |
| `audio_demo` | `tests/audio_demo.py` (Task 7.9): the player's offline audio render is byte identical twice, 48 kHz stereo float, pans right at 1 s and left at 4 s, stats; the device path against SDL's dummy driver; usage errors |
| `assert_smoke` | runs `stok_assert_demo`, which fails an assertion on purpose: must log `file(line)` and terminate; in release builds `STOK_ASSERT` must be compiled out and `STOK_VERIFY` must not |

## Logging, asserts and crashes (`stok/core/log.hpp`, `assert.hpp`, `crash.hpp`)

- **Log lines:** `[HH:MM:SS.mmm] [level] [category] message`, plus `(file:line)` for error and critical. Warn and above
  go to stderr, everything else to stdout, and to every log file added with `logAddFileSink()`. Warn and above are
  flushed immediately. Level names are `trace debug info warn error critical off`.
- **Categories:** declare once with `STOK_DEFINE_LOG_CATEGORY(Name, "name")` (and `STOK_DECLARE_LOG_CATEGORY(Name)` in
  a header if other files log to it). Built in: `core`, `assert`; the player adds `player`. Each category has its own
  minimum level (default info); change one by name or all with `"*"` (`player --log-level`). Disabled levels do not
  format their arguments. The message uses `std::format` syntax and is required.
- **Counts:** `logCounts()` feeds `counters.log.warnings`, `log.errors` and `log.critical` in the stats file.
- **Asserts:** `STOK_ASSERT` exists in `debug` and `dev` builds (compiled out in `release`: the condition is not
  evaluated); `STOK_VERIFY` is always on and always evaluates. A failure logs `file(line): (condition) message` at
  critical level in the `assert` category, flushes, then breaks into an attached debugger or aborts (exit code 3).
  Tests replace that with `setAssertHandler()`.
- **Crashes:** `installCrashHandler()` logs the code and address of an unhandled exception and flushes. Minidumps are Task 12.3.
- spdlog stays private: no public header includes it.

## Virtual file system (`stok/core/vfs.hpp`)

Code never uses real disk paths: it uses `scheme://relative/path` with the schemes `engine://`, `project://`, `user://`
and `cache://`. A scheme can have several folder mounts; reads try the highest priority first (equal priority: the most
recently mounted), writes go to the highest-priority *writable* mount and are atomic (temp file + rename). API: `mountFolder`,
`unmountFolder`, `exists`, `readFile`/`readText`, `writeFile`, `listDirectory` (merged over the mounts), `resolveToDisk`
(for tools and for handing a path to another library, such as the log file), `stats()`. Archive (`.stokpak`) mounts are Task 12.1.

The player mounts: `engine://` = `<exe>/engine_assets` (read-only), `project://` = the project folder (read-only),
`user://` = `--user-dir` or `%APPDATA%\Stokbrot\<project>` (writable), `cache://` = `<project>/.cache` or `<user>/cache` (writable).
`--stats`, `--log` and `--input-script` accept `user://...` paths.

**Path rules** (`parseVfsPath`, checked on every call): forward slashes only; no empty, `.` or `..` segments (so no
escapes, even ones that would stay inside); no leading slash, `:` (drive letters, NTFS streams) or backslash; no control
characters or `<>"|?*`; no segment ending in `.` or space (Windows treats `a.` as `a`); no device names (`con`, `nul`, `com1`,
... with any extension: opening `nul` through a mount would open the NUL device). Names are UTF-8. A symlink or junction
inside a mount that leads outside it is refused (verified by a test that creates a junction). These rules came from probing
Windows behaviour (see the test names under `Vfs:`), not from assumption.
Statistics in the stats file: `vfs.reads`, `vfs.writes`, `vfs.bytesRead`, `vfs.bytesWritten`, `vfs.misses` (lookups that found
nothing, normal for optional files) and `vfs.failures` (invalid paths, refused writes, I/O errors, nothing mounted).

## Assets: GUIDs, `.meta` files, the asset database and the cooked format (`stok/asset/`, Tasks 3.1 and 3.2, decision 023)

`Guid` (`stok/core/guid.hpp`; in `asset` until Task 4.1 moved it to core, because scenes need it) is a 128-bit identity written as 32 hex digits; `Guid::generate()` is random, the null GUID is never valid.
Every source asset has a sidecar `<file>.meta` (JSON, `metaVersion` 1): `{ "metaVersion", "guid", "importer", "settings": {} }`.
The GUID is created once and never changes, so a rename or move keeps every reference valid **if the `.meta` moves with its file**.
Source types come from the extension (`assetTypeFromPath`): model `.gltf .glb`, texture `.png .jpg .jpeg .tga .hdr`, material `.mat`;
other files are ignored.

`AssetDatabase::scan(vfs, "project://assets", fix)` walks the folder through the VFS (a missing folder is an empty database) and fills a
`ScanReport` (also returned by `report()`; `find(guid)`, `findByPath(path)`): the records (GUID, virtual path, type, importer, settings,
hash), sorted by path. The hash is XXH3-64 over the source length, the source bytes and the compact sorted settings text: it does not
depend on the path, and changes when the source or the settings change. Findings:

| Finding | Meaning | Fails the scan? |
|---|---|---|
| missing meta | source without `.meta`; `fix` creates one (new GUID, importer = type name, empty settings), otherwise it is only listed | no |
| orphan meta | `.meta` whose source is gone; reported, never deleted | no |
| duplicate GUID | two sources whose `.meta` carry the same GUID (a copied file with its meta); neither becomes a record, nothing is re-assigned | yes |
| invalid meta | not JSON, wrong or missing `metaVersion` / `guid` / `importer` / `settings`; never overwritten, not even with `fix` | yes |
| I/O error | a source or `.meta` that cannot be read, or a `.meta` that cannot be written (the scheme needs a writable mount) | yes |

`stok_cooker scan --project <folder or .stokproj> [--fix]` mounts the project as writable `project://`, prints `ScanReport::toJson()` (schemaVersion 1:
`ok`, `stats`, `assets`, `createdMetas`, `missingMetas`, `orphanMetas`, `duplicates`, `invalidMetas`, `ioErrors`) on stdout and nothing else
(console logging is off in this command). Exit codes: 0 ok, 1 the scan has errors, 2 bad usage or project. The player never writes into `project://`.
Log category `asset`; Tracy zone `asset scan`; the counters are in the report's `stats` (the player gets `asset.*` counters when it first loads assets, Task 3.3b).
Doctests `Guid: ...` and `AssetDb: ...` in `tests/asset/`.

**Cooked `.stok` files (`cooked_asset.hpp`, Task 3.2).** A fixed 64-byte little-endian header, then the payload (so the payload is 16-byte aligned
in the file); the file is exactly `64 + payloadSize` bytes. Header: magic `STOK`, `formatVersion` (u16, now 1), asset type (u16: 1 model, 2 texture,
3 material), `typeVersion` (u16, the payload layout of that type), `importerVersion` (u16), 4 reserved bytes, GUID (2 x u64), `payloadSize` (u64),
`sourceHash` (u64, the `AssetRecord::hash` the file was cooked from), 16 reserved bytes (the offsets are in the header comment). Files live at
`cache://cooked/<guid>.stok` (`cookedPath`, `writeCookedFile`), which the cooker mounts writable; they are never committed.
`readCooked(bytes, &error)` returns views into the caller's buffer and rejects: a short or truncated file, extra bytes, a wrong magic, a format or type
version other than the current one (message ends with "cook the asset again"), an unknown type, a null GUID, non-zero reserved bytes.
`cookedTypeVersion(type)` and `cookedImporterVersion(type)` are 1 for every type; the task that changes a payload layout (3.3a models, 3.4b textures,
3.5 materials) raises the type version, and an importer change raises the importer version.
`AssetDatabase::needsCook(vfs, guid, &reason)` is true when the cooked file is missing, rejected by `readCooked` (old format or type version, garbage,
truncated), has another GUID or type, was written by another importer version, or has a `sourceHash` different from the database record (the source bytes
or the `.meta` settings changed); the reason is a short sentence. An unknown GUID answers false. It reads the whole cooked file (a header-only read comes
when it matters). `cookCheckStats()` counts checked / stale / up-to-date answers since the last scan.

**Texture importer (Task 3.4b).** `cooker/src/importers/texture_importer.*` (stb_image decoding, DirectXTex mips and BC compression; PRIVATE to `stok_importers`, which now
also links `Microsoft::DirectXTex`; the `importer_link_check` control covers it). The `.meta` settings are `kind` (`color` default: sRGB, BC7; `normal`: linear BC5, red and green;
`mask`: linear BC4, red; `hdr`: linear float BC6H, the default for `.hdr` files and the only kind that accepts them), `mips` (default true) and `quality` (`normal` = BC7 quick mode,
`high` = every BC7 mode; the high search took 100 s for one 2048x2048 texture on 12 cores, the quick mode 4 s). Sizes that are not a multiple of 4 are resized up (cubic); the mip chain
uses the box filter for power-of-two sizes and the triangle filter otherwise (DirectXTex has no box path for those). DirectXTex's own `TEX_COMPRESS_PARALLEL` needs OpenMP, which the vcpkg binary
lacks, so the importer cuts every level into 32-row bands and compresses them on all cores (`std::jthread`); bands begin on block boundaries, so the bytes are identical for any thread count.
The cooked payload (`stok/asset/texture_asset.hpp`, type version 1, importer version 1) is a 64-byte header (`u32` width, height, mipLevels, format code, 48 zero bytes) and the raw chain;
`readTexturePayload` checks the size, a known format code, multiples of 4, the level count and the exact chain size. `loadCookedTexture(vfs, guid, &TextureData, &error)`
(`stok/asset/texture_loader.hpp`) reads `cache://cooked/<guid>.stok` into a `TextureData` for `Renderer::createTexture`. `cook` reports per texture `kind`, `format`, sizes, `mipLevels`, `chainBytes`,
the time per step and the decode-back error of level 0 (`psnrDb`, `maxError`; the compressed level is decompressed and compared with the image that went in). Measured here: 64x64 colour
BC7 PSNR 40.2 dB (max 10/255), BC5 49.9 dB (max 2), BC4 51.1 dB (max 1), 2048x2048 BC7 quick 52.3 dB (max 2), cook 4.1 s; a cooked BC7 texture sampled on the GPU differs from its source PNG by at most 8/255 per channel
(mean 1.8). Log category `cooker`.

**Asset manager (Task 3.6a).** `stok/asset/asset_manager.hpp`: `AssetManager(renderer, vfs)` with `loadTexture/loadMaterial/loadModel(Guid)` returning typed handles (`TextureRef`, `MaterialRef`, `ModelRef`,
all derived from `AssetRef`: copy = one more reference, destroy = one less). One entry per (type, GUID): a second load is a cache hit; the last handle going unloads the asset at once
(`destroyMesh/destroyTexture`, which the renderer retires through its deletion queue). Dependencies are handles too: a model keeps the materials of its draws' slots
(`modelMaterialGuid`), a material keeps its base colour texture, so a texture lives as long as anything that uses it. States `Queued -> Loading -> Ready | Failed`; `error()` says why. Not Ready and Failed assets
read as a fallback made in code, so callers never null-check: `TextureRef::gpu()` is a 64x64 magenta/black checker, `MaterialRef::data()` the default material, `ModelRef::draws()` one draw of a
unit cube with the checker. A Failed asset (unknown GUID, damaged file, wrong asset type, a model file asked for as texture) logs one warning at the failure (category `asset`) and is kept
while handles to it exist, so asking again does not load or warn again; after the last handle goes, the next ask tries again. A material whose texture fails stays Ready without a texture.
`ModelRef::draws()` applies the Ready materials (base colour factor and texture, alpha cutoff, double sided) to the debug-coloured draws and re-applies them when any asset changed state.
Handles belong to the main thread; a handle that outlives the manager reads Failed and releases nothing (entries are shared, the manager clears their link to it on destruction).
Stats (`publishStats`, `AssetManager::stats()`): `asset.{textures,materials,models}.{queued,loading,ready,failed}`, `.gpu_bytes` (mip chain, or vertices + indices), `.loaded/.failed/.unloaded`
(totals) and `asset.cache_hits`; the player also writes `asset.materials.loaded/missing`. The manager makes two fallback GPU objects (one texture, one mesh) while it exists; the run's `render.textures`/`render.meshes` count them. The player loads `render.debug_model` through it unless `render.model_materials` is false (debug palette, the direct path of `model_loader.hpp`).
Doctests `AssetManager: ...` (`tests/asset/asset_manager_tests.cpp`, real GPU, validation and `gpu.leaks` checked).

**Async loading (Task 3.6b, decision 025).** `AssetManager(renderer, vfs, {.jobs = &jobSystem, .uploadBudgetBytes})`: a load call returns at once with the asset `Queued`; a job on the
manager's `JobGroup` reads and validates the cooked file (`loadCookedTexture/Material/Model`, the VFS is thread-safe) into members of the entry that only the job touches, and pushes the entry onto a mutex-guarded
"done" list. `update()` (once per frame, main thread, never blocks) moves the done entries into a map ordered by request number, sets them `Loading` (read, waiting for the GPU) and uploads them in that order
while the bytes uploaded in this call stay under `asset.upload_budget_kb` (the first asset with data is always taken, so a big asset cannot starve; cheaper ones behind a deferred one may still go).
States change only on the main thread, so the final state of any sequence of loads and drops does not depend on timing or thread count. Uploading brings the dependencies (a model asks for its materials, a material for its
base colour texture), which are `Queued` in turn; `ModelRef::draws()` picks them up as they become Ready. An entry unloaded while its job runs is dropped when `update()` meets it; `~AssetManager` waits for the group before
it destroys anything. `finishLoading()` blocks (group wait + unbudgeted updates until nothing is pending): for start-up and tests. Without a `JobSystem` loads finish inside the load call (3.6a). cvars: `asset.async` (player: use the
job system, default true), `asset.upload_budget_kb` (default 16384, follows changes). Stats add `asset.updates`, `asset.upload.bytes_last_update`, `asset.upload.deferred_last_update`. The player calls `update()` every frame and
`finishLoading()` once for `render.debug_model` (the screenshot runs want the whole model). Tracy zones `asset read`, `asset upload`, `asset update`. Tests `AssetManager async: ...`, among them a seeded stress run
(10,000 random loads, drops, copies and updates over seven GUIDs, three of them failing) whose final state is compared between the thread pool, `setSingleThreaded(true)` and the synchronous manager; run 30 times in `dev` and under ASan.

**Hot reload (Task 3.7).** Dev builds only (`STOK_DEVELOPMENT`; elsewhere the cvar warns). `asset.hot_reload=true` (with `--project`) starts an `AssetWatcher` (`stok/asset/asset_watcher.hpp`): a thread that every
`asset.watch_interval_ms` (default 500) snapshots path, modification time and size of everything under `project://assets`; only when the snapshot changed it scans the folder with its own `AssetDatabase` (hashing the
sources) and runs `stok_cooker cook --project P --only <guid>` as a subprocess (`process.cpp`, CreateProcess with a pipe on Windows; the cooker is `asset.cooker_path` or `stok_cooker.exe` next to the player) for every asset whose hash
changed since the previous scan and that `needsCook`. A cook that fails (a broken PNG) logs `[error] [asset] hot reload: cooking <path> failed (...)` with the cooker's message and is not tried again until the content changes; the
cooked file, and so the game, keep the old version. Cooks that worked are handed to the main thread, where `AssetWatcher::poll(assets)` calls `AssetManager::reload(guid)` once per frame. `reload` reads the cooked file again (job + `update()` like a load) into
the same entry, so every handle sees the new version; the old GPU texture or mesh is destroyed right after the new one is uploaded (the renderer retires it through the deletion queue); a model reload also reloads the materials
and base colour textures it uses, a material its texture. While the new version is read the entry stays Ready with the old content; if the new file cannot be read or uploaded the entry keeps the old content, logs `[error] reloading <type> <guid> failed, keeping the old version`
and counts `asset.reload_failed`; a Failed entry is simply loaded again. Success logs `[info] [asset] reloaded <type> <guid>`. A reload requested while the entry is loading or reloading is repeated once afterwards. Stats `asset.reloaded`,
`asset.reload_failed`, `asset.watcher.{polls,changes,cooks,cook_failures,reloads_requested}`; Tracy zones `asset watcher scan`, `asset reload`, `asset reload request`. Known limits: a new source file without a `.meta` is ignored until `stok_cooker scan --fix`;
an external file a glTF refers to (`.bin`, image next to the `.gltf`) is not an asset, so changing only it does not recook the model; a half-written file may produce one spurious cook error before the final save fixes it.
Test aids: `render.debug_texture=<guid>` draws a cooked texture over the whole target, `asset.exit_after_reloads=N` ends the run (and takes the `--screenshot`) after N reloads or failed cooks. ctest `hot_reload` (`tests/hot_reload.py`) runs the real player,
waits for the log lines (no sleeps), changes a PNG, checks the colour on screen before and after, then breaks the PNG and checks that the old colour stays and the failure is logged. Doctests `AssetManager reload: ...`.

**Materials (Task 3.5, decision 024).** `.mat` is JSON (`shader` default `mesh`, `baseColorFactor`, `emissiveFactor`, `metallicFactor`, `roughnessFactor`, `alphaMode`
`opaque|mask|blend`, `alphaCutoff` 0..1, `doubleSided`, `textures{baseColor,normal,metallicRoughness,occlusion,emissive}` as GUID strings); an unknown key or a wrong type is an error that names it
(`cooker/src/importers/material_importer.*`, `parseMaterialJson`, `materialToJson`). The cooked payload (`stok/asset/material_asset.hpp`, type 3, type version 1, importer version 1) is 192 bytes:
shader[32], baseColorFactor[4], emissiveFactor[3], alphaCutoff, metallic, roughness, alphaMode, flags (bit 0 doubleSided), five texture GUIDs, 32 reserved zero bytes; `readMaterialPayload` rejects any size
mismatch, bad shader name, unknown alpha mode or flag, non-finite or out-of-range float and non-zero reserved bytes. `loadCookedMaterial` (`stok/asset/material_loader.hpp`) reads it back.
`cook` of a glTF writes its sub-assets before the model: one material per glTF material with the GUID `modelMaterialGuid(model, i)` and one texture per image with `modelImageGuid(model, role, image)`
(role `color` for base colour and emissive, `normal`, `data` for metallic-roughness and occlusion), both `Guid::derive(parent, role, index)` (XXH3-128 of parent, role and index, never null), so they are stable across
re-imports and need no `.meta`. Sub-assets carry the model's source hash. Renderer: base colour factor and texture, alpha mask (`discard` against the cutoff, mesh flag bit 18, cutoff in bits 24..31; needs the
Vulkan 1.3 feature `shaderDemoteToHelperInvocation`, now required) and double-sided (second pipeline `pipeline.mesh_double_sided`, cull none). `alphaMode blend` draws as opaque until Phase 5. The player applies a model's
materials with `applyModelMaterials` (`stok/asset/model_loader.hpp`; missing sub-assets warn once and fall back to the palette colour) unless the cvar `render.model_materials` is false; stats `asset.materials.loaded` / `.missing`.
Doctests `Material: ...`, `Guid::derive: ...`, `Material import: ...` (`tests/asset/material_tests.cpp`); ctest `golden_models` has the alpha-cutout cases (`cutout_front`, `cutout_back`: the ring seen from the front and, double-sided, from behind);
`test_assets/models/cutout.glb` comes from `tools/make_test_models.py`.

**Model importer and `stok_cooker cook` (Task 3.3a).** The cooker is split into the static library `stok_importers` (fastgltf, meshoptimizer and
nlohmann-json, all PRIVATE; `cooker/src/importers/model_importer.*`, `cook.*`, `cooker_log.*`) and the thin `stok_cooker` executable. Nothing else may
link an importer library; the ctest `importer_link_check` fails when `stok_engine` or `stok_player` does (it has a `stok_importers` control).
`stok_cooker cook --project P [--only GUID] [--force]` cooks every asset whose `needsCook` is true (all with `--force`) to
`cache://cooked/<guid>.stok` and prints a JSON report (`ok`, `cooked`, `skipped`, `failed`, `assets`); every asset type has an importer since 3.5. Exit codes as for `scan`. Log category `cooker`.
The model payload (`stok/asset/model_asset.hpp`, type version 2, importer version 3) is `ModelData`: one shared `ModelVertex` array (48 bytes: position,
normal, uv, tangent as float32, `mesh_format.hpp`) and index array, meshes -> submeshes (one per glTF primitive: vertex range, material slot, AABB + sphere),
`lodCount` LOD ranges per submesh (vertex cache / overdraw / fetch optimised, `meshopt_simplify` with `lodRatios` from the `.meta` settings), and the
node instances (world matrices) flattened at import. A missing tangent is zero and `SUBMESH_HAS_TANGENTS` stays unset. The writer is deterministic
(cooking twice gives identical bytes); `readModelPayload` validates all ranges. Known limit: an external `.bin` next to a `.gltf` is not an asset, so
changing only it does not make the model stale (hot reload, 3.7, has to deal with it). Doctests `Model: ...` in `tests/asset/model_importer_tests.cpp`;
test models are generated by `tools/make_test_models.py` into `test_assets/models/`.
Skins and animations (Task 7.8b, decision 054): glTF skin 0 is cooked into the same model asset as a per-vertex skin stream (`ModelSkinVertex`: 4 joint indices u16 + 4 weights, renormalised to sum 1, zero for vertices the skin does not drive; welded together with the vertices), a skeleton (`ModelJoint`: name, parent, local TRS; joints reordered parent first, a root joint under plain nodes takes their transform) and the animations as clips (`ModelClip`: per-joint TRS key tracks; channels on non-joint nodes and morph weights are dropped with a warning; step and cubic-spline samplers are played as linear, with a warning). The node transform of a skinned mesh is dropped (identity instance), as glTF says. The runtime derives the inverse bind matrices from the joint pose and the importer warns when the file's own matrices differ. `stok/runtime/model_animation.hpp`: `makeSkeleton(model)` and `makeClips(model, skeleton)` build the `stok::anim` types (`runtime` may include `anim`). Test model `skinned_arm.glb`; doctests `Skin: ...`.

## Memory tools (`stok/core/memory.hpp`)

- **Tags:** `MemoryTag` (`core platform render physics audio assets script scene temp`) with thread-safe counters per tag:
  current bytes, peak bytes, allocations ever, live allocations (`memoryStats(tag)`). Everything in this header reports to a
  tag; for your own containers use `std::vector<T, TrackedAllocator<T, MemoryTag::Assets>>`. The player puts every tag that was
  used into the stats file as `memory.<tag>.currentBytes / peakBytes / allocations`.
- **`FrameArena`:** one block, pointer-bump `allocate`/`create<T>`/`allocateArray<T>`, `reset()` once per frame, no frees, trivially
  destructible types only. Overflow (also from huge sizes that would wrap) is a `STOK_VERIFY` failure returning `nullptr`; there is
  no hidden heap fallback. Debug and dev builds overwrite the used part with `0xDD` on reset. The player owns one, sized by the
  read-only cvar `mem.frame_arena_kib` (default 1024), and records `frameArena.capacityBytes` and `frameArena.peakBytes`.
- **`PoolAllocator` / `ObjectPool<T>`:** fixed-size blocks with an O(1) free list (last freed is reused first). `allocate()` returns
  `nullptr` when full (counted in `exhaustedCount()`); `free()` reports foreign pointers, interior pointers and double frees and
  leaves the pool intact. Destroying an `ObjectPool` that still has live objects is an assertion failure.
- None of these three classes is thread-safe: one per thread, or lock around them.
- **Zero-allocation check:** the test executable replaces global `operator new/delete` with a **per-thread** counter
  (`tests/support/alloc_counter.hpp`, `AllocationScope`), so the profiler thread cannot disturb a measurement. The test
  "a simulated frame using arena and pools makes zero heap allocations" runs 1000 frames under it.

## Handles (`stok/core/handle.hpp`)

Engine objects (textures, meshes, sounds, entities seen from scripts) are referred to by `Handle<Tag>`: a 32-bit slot index plus a
32-bit generation, 8 bytes, trivially copyable, ordered and hashable. Each kind of object has its own empty tag type, so a texture
handle cannot be passed where a mesh handle is expected (compile-time checked). `HandlePool<T, Tag>` owns the objects:
`create(args...)` constructs in place, `get(h)` returns the object or `nullptr` if the handle is null or stale, `destroy(h)` returns
false (harmlessly) for a stale handle, so a double destroy is safe. Reusing a slot bumps its generation, so an old handle never sees
the new object. Details worth knowing:

- Objects are stored in fixed-size chunks that never move: a pointer from `get()` stays valid until that object is destroyed, and `T`
  need not be movable or copyable. `reserve(n)` allocates the chunks up front; after that, create and destroy do not touch the heap.
- The most recently freed slot is reused first; new slots are handed out in index order.
- A slot whose generation counter would reach 2^32-1 is retired for good (`retiredSlots()`), so a handle can never become valid
  again by wrapping around.
- `raw()` / `fromRaw()` convert to a 64-bit number for scripts and save files; `forEach(fn(handle, object))` visits live objects.
- **Not thread-safe**: concurrent reads (`get`, `forEach`, `size`) are fine while nobody creates or destroys; every `create`/`destroy`
  needs exclusive access (lock, or one pool per thread). The pool reports its chunk memory to the `MemoryTag` given to the constructor.

## Window and main loop (`stok/platform/window.hpp`, `stok/core/frame_clock.hpp`, the player)

**The two clocks.** Simulation runs in fixed steps, exactly `sim.tick_rate` (default 60; the project setting `fixedTickRate` sets
it too) per second of simulated time; presentation runs as often as the hardware allows. Each rendered frame does zero, one or
several ticks, then draws with `alpha` in [0, 1), the fraction between the last two simulation states. `FrameClock::advance(dtNs)`
keeps its accumulator in integers (nanoseconds x ticks per second), so the tick count over any duration is *exactly*
`floor(simulated seconds x rate)`: no floating-point drift (tested over a million frames and with random frame times). A frame longer than
`sim.max_frame_time_ms` (default 250) is clamped, so a debugger break costs at most 15 ticks at 60 Hz, never thousands.
Negative frame times count as zero. Mouse look is applied once per rendered frame, never inside a tick.

**`Window`** wraps an SDL3 window; SDL stays out of the header. `Window::create(config, &error)`, then **one** static
`Window::pollEvents()` per frame pumps SDL's single global event queue and updates every window (two windows each draining the
queue would steal each other's events). The state (`size`, `pixel size`, `minimized`, `focused`, `closeRequested`, `resized`) is driven
by events, never by polling flags: SDL's dummy driver ignores minimize requests, which the tests found by probing. `resized` means
"the size really changed since the last poll" (creating a window also sends a size event, which is ignored). SDL video is reference
counted: it starts with the first window and stops with the last. Keyboard, mouse and gamepad events go to the `InputState` passed to
`pollEvents(&input)` (below); with `nullptr` they are dropped.

**Headless** = SDL's `dummy` video driver: the same code runs with no display (`stok_player --headless`, every test).
A headless window cannot be created while SDL already runs another driver (reported). Other drivers present here: `windows`, `offscreen`.

**The player loop**, per iteration: `Window::pollEvents()`; window closed -> leave; minimized (or, with a real window, unfocused)
-> sleep `app.background_sleep_ms` and skip (the sleeping time is not game time); otherwise measure the frame time,
`clock.advance`, run `step.ticks` ticks, present with `step.alpha`, and (real-time runs only) sleep `app.frame_sleep_ms` (default 1 ms) as a
stand-in for vsync until the renderer exists. `--frames N` counts *rendered* frames. `--fixed-dt SECONDS` replaces the real clock by a
constant frame time (rounded to whole nanoseconds) and removes all sleeping, so N frames always give exactly
`floor(N x dt_ns x rate / 10^9)` ticks. Note the rounding: 600 frames of 16,666,666 ns give 599 ticks, of 16,666,667 ns give 600.
Stats: `sim.frames`, `sim.ticks`, `sim.clampedFrames`, `sim.skippedFrames`, `sim.tickRate`, `sim.wallNanoseconds` (loop duration) and
`sim.simulatedNanoseconds` (so a real-time run can be checked: ticks == floor(simulated x rate) exactly, simulated trails wall by one frame),
`run.fps`, `run.videoDriver`, `run.fixedDtNanoseconds`.

## Input device layer (`stok/platform/input.hpp`)

The device layer turns keyboard, mouse and gamepad activity into state. The action layer on top of it is below.

- **Typed text (Task 6.1).** Characters are not events: with `WindowConfig::textInput` SDL's text input is started and `Window::pollEvents(&input)` appends each
  `SDL_EVENT_TEXT_INPUT` to `InputState::textInput()` (UTF-8; `endFrame()` clears it). Scripts and traces do not carry text. Only text fields read it
  (`feedUiInput` hands it to ImGui).

- **One event type.** Everything that happens to a device is an `InputEvent`, from SDL (`Window::pollEvents(&input)`, translated in the private
  `sdl_input.cpp`) or from a script. `InputState::apply()` is the only way the state changes, so a scripted run executes exactly the code a
  real run does. Keys are **physical** keys (97 of them, named like `W`, `Space`, `LeftShift`, `Keypad0`; the SDL scancode table and the names
  come from one list, so they cannot drift apart: a test pushes every key through SDL). Sticks are -1..1 with right and **up** positive (SDL
  has up negative, flipped on the way in), triggers 0..1, mouse motion in raw counts.
- **Two views of the same state.** *Per frame:* `down`, `pressed`, `released`, mouse motion and wheel since the last `endFrame()`; the player calls
  `endFrame()` only after a frame was actually rendered, so a minimized window's skipped iterations lose nothing. *Per fixed tick:*
  `consumeForTick()` returns every press/release edge since the previous call and clears them. **A key pressed and released between two
  ticks is not lost:** the tick sees both edges and `down` is false. With three ticks in a frame only the first sees an edge; with no tick
  in a frame the edge waits for the next frame's first tick (all three cases are checked end to end through the player).
- **OS key repeat** (a held key sending key-down again) is ignored. **Focus loss** releases everything that is held, for the frame and for the
  tick view, so a key released while another window had the focus cannot stay "down". Disconnecting a gamepad does the same for its buttons.
- **Gamepads:** up to 4 slots, opened and closed as SDL announces them (a test attaches a real SDL *virtual* gamepad). Dead zones are cvars
  (`input.gamepad_deadzone` 0.15, `input.trigger_deadzone` 0.05, both saved, live): a **radial** zone that looks at the whole stick vector,
  reads exactly zero inside the circle and is rescaled outside so the rim maps to 0 and full deflection to 1, with the direction kept.
- **Relative mouse mode** (`Window::setRelativeMouseMode`) hides and captures the pointer and delivers raw motion. SDL does **not** apply the
  operating system's pointer acceleration to it unless `SDL_MOUSE_RELATIVE_SYSTEM_SCALE` is set (it is off by default, read from the SDL
  headers). The player does not switch it on yet (no gameplay); feel is a 🧑 check once there is something to aim at.
- **Scripts** (`stok/platform/input_script.hpp`, moved here from `core` because they need the key names): `{"frame": N, "type": "key_down", "key": "W"}`
  and ten more event types; names are case-insensitive; a bad file is rejected as a whole with the index of the bad event. Events of
  frame N are applied before that frame's ticks, in file order. While a script runs, real devices are ignored. Stats: `inputEvents` (script size),
  `input.eventsApplied`, `input.gamepads`, `input.scriptEventsUnplayed` (events scheduled after the last frame are also warned about).
- **Traces** (`--input-trace`, `stok/platform/input_trace.hpp`): per rendered frame the keys/mouse/gamepad state, the frame's edges, and one entry per
  tick with the edges that tick consumed (cut off after 200,000 frames, and says so).

## Input actions (`stok/platform/input_actions.hpp`, Task 7.1, decision 046)

- **Config:** JSON, version 1 (full grammar at the top of the header): `contexts` (name, priority, `blocking`, `enabled`) holding `actions` (name, type `button`/`axis1d`/`axis2d`, optional `clamp`, `bindings`). Binding forms: `key`, `mouse`, `gamepad` (buttons); `keys` (1D: negative/positive, 2D: up/down/left/right), `wheel`, `trigger`, `axis`, `stick`, `mouse` motion (axes), each with `scale` and, for 2D, `invert_y`. A bad file is rejected whole; the error names file, context, action and binding index. Action names are unique in a file.
- **Evaluation:** `ActionState state(map); state.update(input)` once per rendered frame before `InputState::endFrame()`; then `down/pressed/released/value/vec2` by `ActionId` or by name (unknown names read as zero and warn once). Button edges are the raw device edges, so a tap inside one frame gives pressed and released; a second binding going down while the first is held is not a new press. Axis bindings add up; the sum is clamped to -1..1 (2D: length 1, direction kept) unless `"clamp": false` (mouse look). Gamepad bindings use the pad with the largest reading, after the radial dead zone.
- **Contexts:** walked from the highest priority down (stable for equal priorities); an enabled `blocking` context hides every lower one (its actions read as zero, a held button gets a `released`). `setContextEnabled(name, bool)` re-evaluates which actions are active at once; the next `update()` shows the effect. A press made while a context hides an action does not count as pressed when the context closes.
- **Per tick:** `tickPressed/tickReleased(action, TickInput)` map the edges of `InputState::consumeForTick()` onto button actions with the contexts enabled now.
- **Observability:** log category `input.actions`, Tracy zones `ActionMap::parse/load`, `ActionState::update`, `ActionState::stats()` (`updates`, `buttonPresses`, `activeBindings`, `blockedActions`, `contextChanges`); not yet written to the player stats because nothing in the player uses actions yet.
- **Tests:** `Actions: ...` (13, `tests/core/input_actions_tests.cpp`) play input scripts frame by frame through `InputState` and check the actions each frame. Not done: runtime rebinding and saving overrides, chords, hold/double-tap triggers.

## Debug drawing (`stok/core/debug_draw.hpp`, Task 7.2, decision 047)

- **Collector:** `DebugDraw` (core, no GPU) gathers lines: `line`, `lineStrip`, `box`, `obb`, `sphere`, `circle`, `capsule`, `cross`, `arrow`, `axes`, `grid`, `frustum`. Each takes a colour (0..1, sRGB as shown), a `duration` in seconds (0 = one rendered frame) and a `DebugDepth` (`Test` = hidden by geometry, `Always` = on top). `endFrame(dt)` once per rendered frame, after rendering, ages and drops finished lines. A shape that does not fit in `setMaxLines` (default 200,000, both buckets together) is dropped whole and counted (`stats().linesDropped`, one warning on log category `debug.draw`); `setEnabled(false)` refuses new shapes.
- **Rendering:** `RenderView::debugLines` / `debugLinesOverlay` (spans of `DebugVertex`, 16 bytes, pairs = lines; from `DebugDraw::depthTested()` / `overlay()`). `shaders/debug_lines.slang` pulls vertices from a per-frame-slot mapped buffer by address (push constants: view-projection + address), line list topology, 1 px wide, alpha blended into the HDR scene target after the meshes and quads, depth tested with `GREATER_OR_EQUAL` (reversed-Z) and no depth write for the first set, no depth test for the overlay set. So they are tone mapped with the scene. Not drawn in the `EntityId` view (picking). Stats `render.debugLines` (drawn so far), `render.debugLineBytes` (last upload); Tracy zones `draw debug lines`, `upload debug lines`, `DebugDraw::endFrame`.
- **Tests:** `DebugDraw: ...` (10, `tests/core/debug_draw_tests.cpp`, shape geometry, expiry, capacity) and `DebugLines: ...` (3, `tests/render/debug_lines_tests.cpp`, real GPU: colour, depth test versus overlay, EntityId view). Not done: cvars (`debug.draw`, max lines) until a consumer such as the physics debug view (7.3) wires them, text, filled shapes, wide lines, drawing after post-processing.

## Physics world (`stok/physics/physics_world.hpp`, Task 7.3, decision 048)

- **What:** `PhysicsWorld::create(PhysicsConfig, &error)` wraps Jolt 5.6.0 (PRIVATE dependency, module `physics` includes `core` only). Metres, kilograms, seconds, Y up. Bodies are `PhysicsBodyId`s (Jolt's index + sequence number: a destroyed id is refused everywhere, never reused until the sequence wraps); shapes are box, sphere and capsule (`PhysicsShapeDesc`), body types Static / Kinematic / Dynamic.
- **Layers:** up to 16 named layers with a symmetric collide matrix (`PhysicsLayerDesc::collidesWith`, naming a pair on one side is enough). Defaults: `static`, `dynamic`, `character`, `trigger` (table in the header). A static layer holds only static bodies, a moving layer only dynamic and kinematic ones (checked at creation and in `setLayer`, which also wakes the body).
- **Stepping:** `step(dt)` (0 < dt <= 0.25) runs `PhysicsSystem::Update` on the caller's thread with a single-threaded job system; the same bodies and calls give bit-identical results (test). Call it from the fixed tick. Wired into the world by `PhysicsRuntime` (Task 9.1, below).
- **Observability:** log category `physics`, Tracy zones `PhysicsWorld::create/createBody/step/debugDraw`, `reportStats(FrameStats&)` sets `physics.bodies`, `.activeBodies`, `.steps`, `.bodiesCreated`, `.bodiesDestroyed`, `.updateErrors`, `.stepMicros`, `.totalStepMillis`. `debugDraw(DebugDraw&, depth)` outlines every body (static grey, awake dynamic green, sleeping blue, kinematic yellow) through Task 7.2.
- **Tests:** `Physics: ...` (11, `tests/physics/physics_world_tests.cpp`, no GPU): box drop rest height, free fall against the closed form, a 6-box stack, bit-identical double run, layers, kinematic push, impulses and forces, stale ids, bad input, sphere and capsule rest height, stats and outlines. Not done: , the character (7.6), mesh and heightfield shapes, joints, ECS components, cvars.

### Physics queries and surfaces (Task 7.4, decision 049)

- `raycast` (closest), `raycastAll` (each body once, closest first, `maxHits`), `sphereCast`, `overlapSphere`, `overlapBox` on the state of the last `step()` / `setPosition`. `PhysicsQueryFilter{layerMask, ignore}`; `layerMask({"static","dynamic"})` builds the mask from layer names. A ray starting inside a body does not hit its inside faces.
- `PhysicsHit{body, position, normal, distance, surface, userData}`. Surfaces: `PhysicsConfig::surfaces` (default `{"default"}`, max 255), `PhysicsBodyDesc::surface`, `surfaceName/surfaceIndex/surface/setSurface`.
- Stats `physics.queries`, `physics.queryHits`; Tracy zones `PhysicsWorld::raycast/raycastAll/sphereCast/overlapSphere/overlapBox`. Tests: 7 more `Physics: ...` cases against known geometry (boxes, sphere, capsule, layer masks, ignore, sphere cast stop distance, overlaps, bad input).

### Triggers and contact events (Task 7.5, decision 050)

- `PhysicsBodyDesc::sensor` makes a Static or Kinematic body a trigger volume (overlaps, no response); `contactEvents` opts a solid body into reporting. `PhysicsWorld::contactEvents()` returns the `PhysicsContactEvent{kind Begin/End, sensor, a, b, userDataA/B, position, normal}` list of the last `step()`, sorted by (a, b, kind); `touching(id)` lists the bodies currently paired with `id`.
- A sensor is `a`; otherwise `a` has the lower id and the normal points a to b. Sensors detect moving bodies only. A destroyed body's End shows up in the next step. Events are identical across runs (test).
- Stats `physics.contactBegins/contactEnds/contactEvents/touchingPairs`. Tests: 5 more `Physics: ...` cases (fall through a sensor, touching and destroy, kinematic mover into a static sensor, solid opt-in with normal, determinism and bad sensor). Not done: stay events, contact impulses for impact sounds, ECS trigger components.

### Character controller (Task 7.6, decision 051)

- `PhysicsWorld::createCharacter(PhysicsCharacterDesc)` (feet position, radius, height, crouchHeight, maxSlopeDegrees, stepHeight, jumpHeight, mass, layer) returns a `PhysicsCharacterId`; `updateCharacter(id, {velocity, jump, crouch}, dt)` once per tick; `characterState(id)` gives feet position, velocity, ground (Air/Steep/Ground), ground normal, ground body and its surface, crouched, height; `characterBody(id)` is the inner body for sensors and queries; `teleportCharacter`, `destroyCharacter`.
- Behaviour pinned by numbers in `tests/physics/character_tests.cpp` (`Character: ...`, 10 cases): rest height within 3 cm, walking speed, wall slide, 0.2 m stairs climbed and a 0.6 m step refused, 30 degree slope climbed and 60 degree refused (limit 45), steep ground slides, jump apex equals jumpHeight (1.2 m within 2 percent, air time 0.99 s), no double jump, crouch height 1.0 and refusal to stand under a 1.4 m ceiling, sensor Begin/End, ground surface, bit-identical runs, bad input.
- Stats `physics.characters`, `physics.characterUpdates`; Tracy zones `PhysicsWorld::createCharacter/updateCharacter`; log category `physics`. Not done: acceleration/air control curves, pushing dynamic bodies, moving-platform tests, ECS component, input wiring; feel tuning is a human check (docs/HUMAN_CHECKS.md).

### Camera rig (`stok/core/camera_rig.hpp`, Task 7.7, decision 052)

- `CameraRig::update(CameraRigTarget{feet, eyeHeight}, lookDelta, dt, probe)` once per frame returns a `CameraRigPose` (position, orientation, forward, pivot, yaw, pitch, armLength, armBlocked, mode, `bodyHiddenFromOwner`, `armsVisible`). First person: eyes, body hidden from the owner, arms shown. Third person: `armLength` behind the pivot (optional `shoulderOffset`), arm shortened at once by the probe (never below `minArmLength`), grows back at `zoomOutSpeed`, body shown, arms hidden. `setMode` / `toggleMode` keep yaw, pitch and the followed position. Yaw 0 / pitch 0 look down -Z, positive yaw turns left, positive pitch looks up; pitch is clamped (85 degrees by default).
- `PhysicsWorld::cameraProbe(filter)` sweeps a sphere with `sphereCast`: leave out the character (`filter.ignore = characterBody`) and triggers (layer mask).
- Stats `camera.updates/probes/blockedUpdates/modeSwitches`, Tracy zone `CameraRig::update`, log category `camera`. Tests: `CameraRig: ...` (9 numeric cases, no physics) and `Camera: the spring arm ...` (against a wall, a trigger and the floor, `tests/physics/character_tests.cpp`). Not done: ECS camera/rig components and the glue that applies the pose and flags, smoothing, aim offsets, shake; feel is a human check.

## GPU device (`stok/gpu/gpu_device.hpp`)

`GpuDevice::create(config, &error)` makes the Vulkan instance, picks a physical device and creates the logical device with one
graphics queue; the destructor waits for the GPU, then destroys device, debug messenger and instance. **Vulkan stays private**
(decision 013): the public header has no Vulkan type, only `GpuDeviceConfig`, `GpuDeviceInfo` (name, type, API version, driver,
whether validation is really on) and the counters. Vulkan is loaded at run time by **volk**; instance and device come from
**vk-bootstrap** (both 1.4.363, matching the SDK). Only one `GpuDevice` may exist at a time. The Vulkan loader is loaded on the
first `create()` and stays loaded until the process ends (vk-bootstrap caches its function pointers).

- **Requirements:** Vulkan 1.3 and the features in `gpuRequiredFeatures()`: `samplerAnisotropy`, `shaderInt64`, `textureCompressionBC` (3.4a) (1.0),
  `shaderDrawParameters` (1.1), `bufferDeviceAddress`, `scalarBlockLayout`, `timelineSemaphore`, `descriptorIndexing`,
  `runtimeDescriptorArray`, `descriptorBindingPartiallyBound`, `descriptorBindingVariableDescriptorCount`,
  `descriptorBindingSampledImageUpdateAfterBind`, `shaderSampledImageArrayNonUniformIndexing` (1.2), `dynamicRendering`,
  `synchronization2`, `shaderDemoteToHelperInvocation` (3.5, for `discard`) (1.3). The engine checks this table itself for every device and prefers discrete > integrated > virtual > CPU;
  if none qualifies the error lists each device and what it lacks, e.g. `NVIDIA GeForce RTX 3060 Ti (discrete, Vulkan 1.4.341) lacks:
  feature dynamicRendering (Vulkan 1.3)`. Then vk-bootstrap selects that device with the features required, which enables them.
  Extra device extensions can be required through `GpuDeviceConfig::requiredExtensions` (missing ones are named the same way).
- **Validation:** cvar `gpu.validation` (default on in `debug` and `dev`, off in `release`; read when the device is created) enables
  `VK_LAYER_KHRONOS_validation`; if the layer is not installed that is a warning and the run continues without it. The debug messenger
  (warning and error severity; general, validation and performance types) logs every message in category `gpu` and counts it:
  `gpuValidationCounts()`, process-wide like `logCounts()`. The callback never asks a layer to skip a call.
- **Testing the failure path:** cvar `gpu.simulate_missing_feature=<name>` makes the check treat one required feature as missing
  (an unknown name is rejected by the cvar). `debugSubmitMessage()` sends a message through the messenger so a test can prove
  counting works; the real layer-to-counter path was checked by hand once with a deliberately leaked `VkDevice` (decision 013).
- **Implicit layers** (Steam, EOS, NVIDIA's own) stay on in tests as in real runs: they produce no messages today, and disabling all
  of them with `VK_LOADER_LAYERS_DISABLE` also removes the driver's layers and makes the loader warn.
- Stats (with `--headless-vulkan`): `run.gpu.device`, `run.gpu.type`, `run.gpu.apiVersion`, `run.gpu.driver`, `run.gpu.validation`,
  `counters.gpu.validation.errors`, `counters.gpu.validation.warnings` (counted after the device is destroyed, so leak reports are included),
  `counters.gpu.leaks` and the memory counters below.

### GPU resources (`stok/gpu/gpu_resources.hpp`, Task 2.2, decision 014)

Buffers and images are made by `GpuDevice::createBuffer / createImage` and named by generational handles (`GpuBufferHandle`,
`GpuImageHandle`; a stale handle makes `destroy*` return false and `mappedData`/`bufferBytes` return 0). The description structs
use engine enums (`GpuBufferUsage`, `GpuImageUsage`, `GpuFormat`, `GpuMemoryLocation`), never Vulkan types. Memory comes from **VMA 3.4.0**
(`engine/src/gpu/vma_impl.cpp` holds the implementation; VMA gets its functions from volk's `vkGet*ProcAddr`).

- **Locations:** `Device` = video memory (fill it by copying from a staging buffer); `Upload` = CPU-write, persistently mapped
  (`mappedData`); `Readback` = CPU-read, persistently mapped. Render-target images get dedicated blocks.
- **Names and tags:** every resource needs a non-empty debug name (refused otherwise): it goes to `VK_EXT_debug_utils` (when validation
  is on), to the VMA allocation and to the leak report. `GpuMemoryTag` (staging, geometry, texture, rendertarget, readback, misc) is separate
  from the CPU `MemoryTag`: it counts video/upload memory.
- **Invalid descriptions** (no name, size 0, no usage, extent 0, more mip levels than the size has, bad tag) return the null handle and
  a message in `error`; nothing reaches Vulkan.
- **Destroying** with `destroyBuffer/destroyImage` is immediate: only for resources the GPU never used. Anything a frame may have used goes through `retireBuffer/retireImage` (see Frames below).
  The pools are behind one mutex, so any thread may create and destroy.
- **Leak report:** a resource still alive when the `GpuDevice` is destroyed is logged at error level (`leaked buffer 'x' (128 bytes, tag misc)`),
  freed, and counted: `gpuLeakedResources()` / `counters.gpu.leaks`. After that VMA's own statistics must show 0 allocations; anything
  left is also counted. The smoke test requires `gpu.leaks == 0`.
- **Stats** (`GpuDevice::reportStats`, called by the player before the device is destroyed): `gpu.memory.<tag>.bytes` and `.count` for each tag,
  `gpu.memory.total.bytes`, `gpu.memory.vma.blockBytes` (what VMA holds from the driver), `gpu.buffers`, `gpu.images`.
- **Not there yet** (added by the first task that needs them): image views, host flush/invalidate, copies, upload path.
- Internals: `engine/src/gpu/gpu_device_impl.hpp` defines `GpuDevice::Impl` (private; `engine/src/render/` may include it).

### Frames and the deletion queue (`gpu_frames.cpp`, Task 2.3, decision 015)

`beginFrame()` / `endFrame()` (main thread, strictly alternating) run `FRAMES_IN_FLIGHT` = 2 frames: each slot has a transient command pool
and one primary command buffer; one timeline semaphore counts submitted frames (frame N signals N + 1). `beginFrame` waits for the value the slot's
previous frame signaled, runs that slot's deletion queue, resets the pool and opens the command buffer; `endFrame` closes and submits it
(`vkQueueSubmit2`). `frameSlot()`, `framesSubmitted()`, `waitIdle()`.

- **`retireBuffer/retireImage`** (any thread): the handle is stale at once and the memory stats drop, the Vulkan destruction waits in the queue of the
  slot current at that moment and runs once the GPU has finished every frame that could have used the resource. `pendingDeletions()` / `executedDeletions()`.
- **Immediate destroy of an in-use resource** is a bug the validation layer reports (VUID-vkDestroyBuffer-buffer-00922); a test provokes it on purpose
  with `debugFillBuffer` (records a fill into the open frame) and checks `gpu.validation.errors` rose.
- **Shutdown:** the destructor waits idle, runs all queues, reports leaks, then destroys pools and the semaphore, so pending retirements are not leaks.
- **Stats:** `gpu.frames`, `gpu.deletions.pending`, `gpu.deletions.executed`. The player runs one renderer frame per player frame (below).

## Rendering and golden images (`stok/render/renderer.hpp`, `stok/core/image.hpp`, Task 2.4, decision 016)

`Renderer::create(device, {width, height}, &error)` makes the **offscreen target** (`Rgba8Srgb`, tag `rendertarget`, name `renderer.target`) and a
**readback buffer** (tag `readback`). `renderFrame(view, captureForReadback)` runs one whole GPU frame (`beginFrame` .. `endFrame`) that clears the target to
`view.clearColor` (linear RGBA) with dynamic rendering; with `captureForReadback` it also copies the target to the readback buffer. Barriers use
synchronization2; the target is discarded and re-cleared every frame, so two frames in flight need only an execution dependency on it, and the
readback buffer has a write-after-write barrier between captures. `readLastCapture(&image, &error)` waits for the GPU and returns the 8-bit RGBA
(row 0 = top) of the last captured frame; it is an error if none was captured. Because the target is sRGB, linear 0.5 reads back as 188 and alpha is not encoded.
The destructor waits idle and frees everything. The render module reaches Vulkan through `gpuInternal(device)` from the private header `gpu/gpu_device_impl.hpp` (decision 016; `GpuDevice::internal()` was replaced by a `friend struct GpuInternalAccess`, and `tools/check_deps.py` fails on `gpuInternal` outside gpu/render and on Vulkan/VMA/volk includes in public headers or clients).

**Presentation (Task 2.5, decision 017).** When the device is created with a `Window` (created with `vulkan = true`, else `GpuDevice::create` fails with a reason), it owns the surface and a swapchain (BGRA8 sRGB, `max(3, minImageCount)` images, present mode from cvar `gpu.present_mode` = fifo|fifo_relaxed|mailbox|immediate, unsupported falls back to fifo). `renderFrame` acquires an image, resizes the offscreen target to the swapchain extent if it differs, blits the target to the image and presents in `endFrame`. Resize / out-of-date / suboptimal recreate the swapchain with `oldSwapchain` (old one retired through the deletion queue); a zero-area or minimized window skips acquire and present (frames still run, `gpu.swapchain.skipped`). Stats: `gpu.swapchain.{acquired,presented,recreations,outOfDate,skipped}` and run value `gpu.presentMode`. The player now creates device, renderer and swapchain in every non-headless run (so `app.frame_sleep_ms` no longer applies when presenting; vsync paces).

- **cvars:** `render.width`, `render.height` (1..16384, default 1280x720) and `render.clear_color` (linear `"r g b [a]"`, each 0..1; default `0.02 0.02 0.04 1`) and `render.test_triangle` (bool, default false, Task 2.6) and `render.test_cube` (bool, default false, Task 2.7) and `render.test_scene` (string, default empty, Task 2.8: `overlap_a`, `overlap_b` or `convention`), all read when the player creates the renderer.
- **Stats:** `render.frames`, `render.width`, `render.height`, `render.captures`, `render.resizes`, `render.targetBytes`, `render.depthBytes`, `render.drawCalls`, `render.meshes`, `render.triangles`; Tracy zones `Renderer renderFrame`, `clear pass`, `copy to readback`, `test triangle`, `draw meshes`, `Renderer createPipelines`, `Renderer createMesh`, `Renderer destroyMesh`; log category `render`.
- **Pipelines and shaders (Task 2.6, decision 018).** `gpu_pipeline.cpp` (private, in `GpuDevice::Impl`): `createShaderModule` (refuses anything that is not SPIR-V: size multiple of 4, magic number), `createGraphicsPipeline(GpuGraphicsPipelineDesc)` (dynamic rendering: colour formats instead of a render pass; viewport and scissor are dynamic; no vertex input yet, vertex pulling comes in 2.7; optional alpha blend; measures cache hits with the pipeline creation feedback) and one `VkPipelineCache`. Public: `GpuDevice::loadPipelineCache(data, bytes)`, `pipelineCacheData()`, `pipelineStats()`. With `RendererConfig::vfs` the renderer loads `cache://pipeline_cache.bin`, reads `engine://shaders/triangle.spv`, builds the triangle pipeline (a missing or broken shader makes `Renderer::create` fail with the path), and at shutdown saves the cache if this run created a pipeline that was not a hit. `RenderView::drawTestTriangle` (cvar `render.test_triangle`, player only) draws `shaders/triangle.slang`. Stats: `gpu.pipelines`, `gpu.pipelines.cacheHits`, `gpu.pipelines.createMs`, `gpu.shaderModules`, `gpu.pipelineCache.bytes`; Tracy zones `create graphics pipeline`, `create shader module`, `load pipeline cache`, `get pipeline cache data`. Golden: `tests/golden/triangle_128x96.png` (cold and warm cache both compared in `golden_clear_color`); doctests `Pipeline: ...` (6) in `tests/render/pipeline_tests.cpp`.
- **Uploads, meshes and vertex pulling (Task 2.7, decision 019).** `GpuDevice::uploadToBuffer(dst, offset, data, size)` (`gpu_upload.cpp`) copies through a temporary `Staging` buffer and a one-shot transfer submit on the graphics queue, waits for a fence, and ends with a barrier that makes the copy visible to every later read; it is synchronous and main-thread only, and refuses a stale handle, a buffer without `TransferDst` and a range outside the buffer before Vulkan is called. `GpuDevice::bufferAddress(handle)` gives the GPU address of a `DeviceAddress` buffer (0 otherwise). `Renderer::createMesh(MeshData, name)` makes a vertex buffer (`DeviceAddress|TransferDst`, 6 floats per `MeshVertex`) and a 32-bit index buffer (`Geometry` tag), uploads both, and returns a `MeshHandle`; `destroyMesh` retires the buffers (frames in flight may still draw them) and the renderer frees what is left. `RenderView::meshes` (`MeshDraw`: handle + column-major model matrix) and `RenderView::viewProjection` are drawn after the clear and the triangle with `vkCmdDrawIndexed`; `shaders/mesh.slang` has no vertex input: it reads positions and colours from the buffer address in a push constant (72 bytes: 4x4 matrix + address), and the CPU sends `viewProjection * model`. The mesh pipeline culls back faces with `frontFace = COUNTER_CLOCKWISE`, which is right when the view-projection flips y for Vulkan (see Conventions); there is no depth buffer until 2.8. `stok/render/test_scene.hpp` has `makeColorCube()` and `makeTestCubeViewProjection()` (isometric); the player draws them with `--set render.test_cube=true`. Stats: `gpu.uploads`, `gpu.upload.bytes`, `gpu.upload.ms`, `render.meshes`, `render.triangles`; Tracy zones `GpuDevice uploadToBuffer`, `wait for upload`, `draw meshes`. Golden: `tests/golden/cube_128x96.png` (in `golden_clear_color`); doctests `Mesh: ...` (6) in `tests/render/mesh_tests.cpp`.
- **Depth, reversed-Z and the camera (Task 2.8, decision 020).** The renderer owns a `D32_SFLOAT` depth image (`renderer.depth`, tag `rendertarget`, always the size of the colour target and recreated with it) next to the colour target. Every frame it is discarded (`UNDEFINED` -> `DEPTH_ATTACHMENT_OPTIMAL`, with a write-after-write dependency on the previous frame's depth writes), cleared to **0** and tested with **GREATER**, so nearer fragments (larger value) win and draw order does not matter; the mesh pipeline tests and writes depth, the test triangle only has the attachment. `GpuGraphicsPipelineDesc` got `depthFormat/depthTest/depthWrite/depthCompare` (a pass with a depth attachment needs a pipeline that names its format). `stok/render/camera.hpp` (GLM types, written by hand in `camera.cpp`, not `glm::perspective`): `makeLookAt` (right-handed, looks down -Z), `makePerspective(fovY, aspect, near, far)` and `makeOrthographic(halfWidth, halfHeight, near, far)` produce Vulkan clip space directly: y points down and depth is near = 1, far = 0; `Camera` (position, target, up, fovY, near, far) with `cameraView / cameraProjection / cameraViewProjection(camera, aspect)`. The old isometric test cube view (`makeTestCubeViewProjection`) uses reversed depth too. `test_scene.hpp` has the named scenes of `render.test_scene`: `overlap_a` (two cubes, far one drawn last), `overlap_b` (other side, far one drawn first), `convention` (+X red, +Y green, +Z blue bars). Goldens: `tests/golden/{overlap_a,overlap_b,convention}_128x96.png` (compared with `--tolerance 8 --max-diff-fraction 0.005`); doctests in `tests/render/camera_tests.cpp` and `depth_tests.cpp`.
- **Cooked meshes in the renderer (Task 3.3b).** `MeshVertex` is now the engine vertex (48 bytes: position, normal, uv, tangent; the same layout as the cooked `ModelVertex`, asserted equal in `stok/asset/model_loader.cpp` because `render` cannot include `asset`), so there are no vertex colours any more. `MeshDraw` carries a linear `baseColor` factor, an optional `TextureHandle` (sampled with the Trilinear sampler through the bindless table), an index range (`firstIndex`, `indexCount`, 0 = to the end) and a `vertexOffset` (a submesh of a shared vertex array: `vkCmdDrawIndexed` base vertex), and the test aid `axisColors` (the old cube face colours, derived from the object-space normal in the shader). `shaders/mesh.slang` is unlit: `baseColor * texture`; `RenderView::debugView = Normals` shows the world-space normal (`n * 0.5 + 0.5`, from a normal matrix computed per draw). The mesh, quad and UI pipelines now share one pipeline layout (set 0 bindless textures, set 1 sampler, 128 bytes of push constants, vertex + fragment). `stok/asset/model_loader.hpp`: `loadCookedModel(vfs, guid)` (reads `cache://cooked/<guid>.stok`, checks type and payload), `uploadModel` (one renderer mesh, one draw per instance and submesh at LOD 0, base colour from a debug palette by material slot until materials exist in 3.5) and `destroyModel`. Player cvars (read at start): `render.debug_model` (GUID of a cooked model, loaded synchronously; failure exits 1), `render.debug_view` (`none` / `normals`), `render.camera_position`, `render.camera_target` (`"x y z"`, used for the debug model). Goldens `tests/golden/{box,multi_node}_{base,normals}_192x144.png` in ctest `golden_models` (`tests/golden/model_golden.py` cooks the test models into a temporary copy of the sandbox, `--update` rewrites the goldens). **Gotcha found with Sponza (Task 3.8):** Slang compiles `SV_VertexID` with the D3D meaning, `gl_VertexIndex - BaseVertex`, so vertex pulling got the index without the draw's `vertexOffset` and every submesh after the first read the first submesh's vertices (tiny test models hid it). `mesh.slang` adds `SV_StartVertexLocation` back; check with `spirv-dis` if you change the vertex shader.
- **Sponza test scene (Task 3.8).** `python tools/fetch_test_assets.py` (`--check` verifies only) downloads the 71 files of `Models/Sponza/glTF` from KhronosGroup/glTF-Sample-Assets at a pinned commit into the git-ignored `test_assets/external/sponza/`, checking each file's SHA-256 from `tools/test_assets_manifest.json` (a mismatch deletes the file and fails; `--update-manifest` is for maintainers who change the commit). Cooking it gives 1 model (103 submeshes, 262,267 triangles at LOD 0, 192,496 vertices), 25 materials and 69 texture sub-assets (BC7 sRGB 1024x1024, 11 mips for base colour); cook time is about 3.5 minutes on the dev machine, almost all BC7 compression, paid once because cooking is incremental. Loading the cooked scene with `render.debug_model` and `render.model_materials=1` and drawing three frames takes about 1 second for the whole player run. ctest `golden_sponza` (label `slow`, `tests/golden/sponza_golden.py`) keeps a persistent copy of the sandbox in `build/<preset>/sponza_work`, checks the counters (103 draws, 262,267 triangles per frame, 25 materials loaded, zero validation messages, zero leaks) and compares two fixed-camera shots (`sponza_{west_to_east,east_to_west}_320x180.png`, unlit base colour with alpha-masked foliage, tolerance 10, up to 1% of pixels) to goldens; without the data it exits 77 and ctest reports it as skipped with the command to run. It is also skipped in the `debug` preset (the unoptimized cooker needs more than 15 minutes for the BC7 textures), and `hot_reload` is skipped outside `dev` (hot reload is compiled only with `STOK_DEVELOPMENT`).
- **Fly camera (Task 3.9).** Player-only debug tool, `player/src/fly_camera.{hpp,cpp}` (log category `camera`, Tracy zone `fly camera`, stats `camera.fly.moved_frames`, `camera.position_mm.{x,y,z}`, `camera.yaw_mrad`, `camera.pitch_mrad`). Created when the player draws a test scene or a debug model, starting from that camera; updated once per rendered frame from the per-frame `InputState` view with the frame's delta (so `--fixed-dt` runs are exact). It replaces the scene camera only after it has moved, so runs without input render exactly as before. Controls: hold the right mouse button to look (the player captures the pointer with relative mouse mode while it is held, unless `--relative-mouse` already did), WASD, E/Space up, Q/LeftCtrl down, LeftShift 4x, wheel x1.25 per notch, gamepad 0 sticks and triggers. Cvars `camera.fly_speed` (m/s, 3) and `camera.look_sensitivity` (rad per raw count, 0.003). It will be deleted when cameras become entities (Phase 4) and the editor has its own (6.2). ctest `fly_camera` drives it with input scripts.
- **BC formats on the GPU (Task 3.4a).** `GpuFormat` += `Bc1Unorm/Srgb`, `Bc3Unorm/Srgb`, `Bc4Unorm`, `Bc5Unorm`, `Bc6hUfloat`, `Bc7Unorm/Srgb` (Vulkan `BC1_RGBA`, `BC3`, ... blocks); the device requires `textureCompressionBC`. Helpers in `gpu_resources.hpp`: `gpuFormatIsCompressed`, `gpuFormatBlockWidth` (4 for BC), `gpuFormatBlockBytes` (8 for BC1/BC4, 16 for the rest), `gpuImageLevelBytes` (whole blocks: a 1x1 level takes one block) and `gpuImageChainBytes`; `gpuFormatBytesPerPixel` is 0 for BC. `createImage` refuses a BC image whose width or height is not a multiple of 4. `GpuDevice::uploadMipChain(image, data, size)` copies a precomputed chain (all levels one after the other, level 0 first, each tightly packed in blocks) with one `vkCmdCopyBufferToImage` region per level and refuses a stale handle, a missing `TransferDst` and a wrong size before Vulkan; `uploadToImage` refuses compressed images. `TextureData::mipLevels > 0` means `pixels` is such a chain (required for BC, no mip generation); `createTexture` checks the multiple-of-4 size, the level count (at most `mipLevelCount`) and the exact byte size, and the view uses the image's own format. Tests (`tests/render/texture_tests.cpp`): `BC: ...` sizes, refusals, and hand-built BC1 (yellow/cyan/white/black blocks) and BC4 (checker) textures sampled back to exact pixel values, all with zero validation errors.
- **Textures, bindless table, HDR target, GPU timing (Tasks 2.9 to 2.12a, decision 021).** `Renderer::createTexture(TextureData, name)` uploads through `GpuDevice::uploadToImage` (staging buffer, mip chain by blits, shader-read layout; `mipLevelCount`) and returns a `TextureHandle`; colour textures are `Rgba8Srgb`, data textures `Rgba8Unorm`. All textures sit in one descriptor array `textures[256]` (set 0, PARTIALLY_BOUND + UPDATE_AFTER_BIND); set 1 holds the five `SamplerKind` samplers (`Nearest, LinearNoMips, Trilinear, Anisotropic, LinearMipNearest`; `render.max_anisotropy`). `QuadDraw` / `RenderView::quads` draw textured quads (`shaders/textured.slang`, 80-byte push constants: mvp, uv scale, texture index); freed slots are reused two frames later. The scene renders into an `R16G16B16A16_SFLOAT` image (`renderer.hdr`) and a `vkCmdBlitImage2` writes it into the 8-bit target; `readLastHdrCapture` reads the float values. `GpuDevice::beginPass(name)/endPass()` add debug labels and timestamp queries (per frame slot, max 32 passes since Task 5.1; was 8); the renderer's passes are `scene`, `blit`, `ui`, `present`; `passTimes()` / stats `gpu.pass.<name>.us`, `.avgUs`, `gpu.pass.total.us`, `gpu.timestamps`. Stats `render.textures`, `render.quads`, `render.hdrBytes`. Goldens `textured_mips_128x96.png`, `bindless_8_128x96.png`; doctests in `texture_tests.cpp`, `pass_timing_tests.cpp`.
- **Lights and PBR shading (Task 5.2, decision 031).** `RenderList::lights` (`RenderLight`: Directional/Point/Spot, colour, intensity in lux or candela, range, cone angles), `camera.position` and `ambient` go into a per-frame-slot scene buffer (`SceneGpu` + `LightGpu[]`, at most `MAX_SHADED_LIGHTS` = 256, the rest in `render.lights.dropped`). `shaders/pbr.slang` (fragment) with `shaders/lib/brdf.slang` (GGX, height-correlated Smith, Schlick, Lambert, range window) and `shaders/lib/mesh_common.slang` (shared structs, 48-byte push constants) is the default view; `shaders/mesh.slang` is only the unlit fragment shader of `base_color` / `normals`. Normal maps decode `(t*255-128)/127` into the glTF frame (bitangent = cross(N,T)*w, green up); the tangent frame is skipped for zero tangents; double-sided back faces flip the normal; Blend materials output alpha; the result is multiplied by `render.exposure` (until 5.8). Four lit pipelines (blend x double-sided). In the lit view opaque draws sort by pipeline then front to back, Blend draws follow back to front. The model importer generates missing tangents (flag `SUBMESH_TANGENTS_GENERATED`, cooked model importer version 2). Test scenes `spheres` (7x7, metal x roughness, own lights) and `transparent`. Cvars `render.exposure`, `render.ambient`; stats `render.lights`, `render.lights.shaded`, `render.lights.dropped`, `render.draws.opaque`, `render.draws.blend`; Tracy zones `sort draws`, `upload lights`. Tests: `tests/render/pbr_tests.cpp` (CPU BRDF reference on 15 pixels vs `readLastHdrCapture`, worst error 0.14%; sRGB byte; blend order; light counters), goldens `spheres_256x256.png`, `transparent_256x256.png` (in `golden_check.py`), `normal_tangent_front_480x432.png` (`golden_normal_tangent`, skipped when `tools/fetch_test_assets.py` was not run; also requires the normal-mapped cells to correlate positively with the real geometry).
- **Depth pre-pass and overdraw counter (Task 5.3, decision 032).** In the lit view `renderFrame` records a `depth_prepass` pass before `scene`: the opaque and alpha-masked draws (`PreparedDraw::depthPipeline`, 2 pipelines by single or double sided, no colour attachment, vertex stage of `pbr.spv`, fragment `shaders/depth.slang` = mask discard only) clear and fill the depth buffer (STORE), a depth barrier follows, and the `scene` pass loads it (LOAD instead of CLEAR) and draws the opaque draws with `litEqualPipelines` (depth test EQUAL, no depth write, entry `fsMainEqual` with `[earlydepthstencil]` and no discard) and the blend draws as before. `RenderView::depthPrepass` / cvar `render.depth_prepass` (default on) turns it off, then the lit pass draws as in 5.2 (entry `fsMain`, which keeps the mask discard and therefore declares no early test). `RenderView::countOverdraw` / cvar `render.overdraw` adds an atomic counter per fragment of the lit shaders (`Atomic<uint> *overdraw` in the 56-byte push constants, viewFlags bit 1; one 256-byte mapped buffer per frame slot, zeroed when the frame is prepared, read when the slot is prepared again). Stats `render.depth_prepass` (last frame), `render.depthPrepass.draws`, `render.overdraw.fragments` (two frames late), `render.overdraw.pixels`; pass `depth_prepass` gives `gpu.pass.depth_prepass.us`; Tracy zone `depth prepass`. A renderer has 12 pipelines now. Tests: `tests/render/prepass_tests.cpp` (identical HDR images with and without it on spheres, transparent and an alpha-masked plane; fewer fragments with it; stats and pass timing), and `golden_check.py` renders `spheres` and `transparent` with `render.depth_prepass=true` and `false` against the same goldens with tolerance 0.
- **Render graph (Task 5.4b, decision 029).** `stok/render/render_graph.hpp` / `render_graph.cpp`: `RenderGraph` plans a frame from declared `use(pass, resource, RgAccess, discard)` calls: culling, stable ordering with `after()` edges (cycles refused), exact barriers (`RgPlan`), per-resource `RgState` carried between frames. `Renderer::renderFrame` builds one graph per frame (depth_prepass, scene, blit, ui, copy_out, present) and turns the `RgBarrier`s into Vulkan barriers; no pass records a barrier itself. Stats `render.graph.passes/.barriers/.transients/.culled`; Tracy zone "render graph compile". Set `STOK_SYNC_VALIDATION=1` (or cvar `gpu.sync_validation`) to enable the synchronization validation layer feature; it needs `gpu.validation`.
- **Cascaded shadow maps (Task 5.5, decision 034).** `computeShadowCascades` (`stok/render/shadow_cascades.hpp`, CPU only, unit-tested) splits the camera frustum into 4 cascades (log/linear mix, `splitLambda`), fits each with a bounding sphere and snaps the origin to whole shadow texels (`stabilize`). `Renderer` owns one D32 2D-array image (`RendererConfig::shadowMapSize`, default 2048, imported into the graph as `shadow_cascades`); the graph pass `shadow` (before `depth_prepass`) draws every `CASTS_SHADOW` / `SHADOW_ONLY` draw once per cascade with `shaders/shadow.slang` (clear 1, LESS, no culling, Blend does not cast). `pbr.slang` samples the array through a comparison sampler (set 2) with shader-side normal offset, slope-scaled depth bias and PCF; only the first directional light with `castsShadows` is shadowed. Settings: `RenderView::shadow` (`ShadowSettings`), cvars `render.shadow.*`. Stats: `render.shadow.cascades/casters/draws/size`, `gpu.pass.shadow.us`. Test scene `shadows`. Limits: no cascade blending, no per-cascade caster culling.
- **Spot and point shadows (Task 5.6, decision 035).** `planShadowAtlas` (`stok/render/shadow_atlas.hpp`, CPU only, unit-tested) gives each `castsShadows` spot one tile and each point light six of a `D32` atlas (`RendererConfig::shadowAtlasSize` 2048 / `shadowAtlasTile` 512, graph resource `shadow_atlas`, pass `shadow_atlas`, before the lit pass), by priority `range / distance` up to `render.shadow.atlas_budget` tiles (default 16, max 32); the rest count as `render.shadow.atlas_dropped`. `shadow.slang` picks the tile matrix from the push constant (`0x100 | tile`); `pbr.slang` `atlasShadow` picks the cube face by dominant axis and filters inside the tile (world-space biases). `render.shadow.atlas_view` draws the atlas as an inset (`atlas_view.slang`). Stats: `render.shadow.atlas_lights/tiles/draws/dropped/size/bytes`, `gpu.pass.shadow_atlas.us`. Test scene `local_shadows`. Limits: no per-tile caster culling, no static-geometry cache (open), seams at cube face borders.
- **Sky and image-based lighting (Task 5.7, decision 036).** `render.environment` (off, sky, `color r g b`, or a `.hdr` virtual path; plus `.sun`, `.intensity`, `.background`) is parsed by the player into `RenderView::environment` (`EnvironmentSettings`; the HDRI is decoded by `decodeRadianceHdr`, `stok/render/hdr_image.hpp`). `Environment` (`src/render/environment.cpp`, `shaders/ibl.slang`) owns the environment cube, irradiance cube, prefiltered specular cube and BRDF LUT (all created with the renderer), baked by the graph compute pass `ibl` only when the mode, sun, colour or HDRI changes. `pbr.slang` `ambientLight` uses them (set 2 bindings 3 to 7; falls back to the constant `render.ambient` when no environment is active); `sky.slang` draws the background first in a lit view. Stats: `render.ibl.recomputes/bytes/active/mode`, `render.sky.draws`, `gpu.pass.ibl.us`. `Renderer::readEnvironmentMap` reads the maps back for tests.
- **Debug views (Task 5.10, decision 039).** `render.debug_view` is one list (`debugViewName`): none, normals, base_color, roughness, metallic, ao, emissive, cascades, shadow_atlas, overdraw, light_count, wireframe, lighting_only, ibl_only, depth, entity_id (picking), velocity (Task 11.1, a compute pass over the lit picture), taa_rejection (Task 11.2), render_scale (Task 11.3, a checker of the internal pixels, upscaled), clusters (Task 11.4, lights per cluster as a heat map), decals (Task 11.5, decals per cluster as a heat map). normals, base_color and wireframe (pipeline `mesh_wireframe`, polygon mode LINE, new required device feature `fillModeNonSolid`) keep the unlit mesh shader; every other one runs the lit shader (`pbr.slang`, mode in bits 4..7 of the push constant `viewFlags`) and so the shadow passes, but shows the raw value: no exposure, no post chain, no sky. shadow_atlas is the lit picture with the atlas inset; overdraw draws every fragment of every draw blended without depth write (no pre-pass), so the brightness counts the layers; light_count is a blue-to-red heat map of the lights that reach the pixel. The player's overlay (`render.ui`) has a "Debug view" dropdown (`drawDebugViewWindow`). Every pass of the frame reports `gpu.pass.<name>.us` (checked: passes in the stats == `render.graph.passes`); a synthetic graph pass needs no hand-written barrier (render_graph_tests).
- **Owners and the view-model pass (Task 5.9, decision 038).** `RenderList::owner` is the owner of the view and `MeshDraw::owner` the owner of a draw (0 = nobody; they match when equal and non-zero). The colour pass skips shadow-only draws, every owner-only draw, and the draws hidden from the owner of the view; owner-only draws of the view's owner form the view-model pass, recorded last in the scene pass with `RenderList::viewModel` (own view-projection and previous one, so its own field of view) and the viewport depth range `[1 - depthRange, 1]` (reversed-Z: nearer than all the world, so a wall never clips the arms; the pass uses the ordinary lit pipelines, so it has the scene lighting and the shadows). Casters: hidden-from-owner draws still cast; an owner-only draw casts only into its owner's view. The draw record carries `previousMvp` (previous view-projection of the pass times `previousModel`) for the motion vectors of Phase 11. The runtime maps `MeshRenderer::{castsShadow, shadowOnly, ownerOnly, hiddenFromOwner, owner}` and `CameraComponent::{owner, viewModelFovY}`. Stat `render.viewmodel.draws`; the view-model draws are inside the `scene` pass time. Test scenes `viewmodel` and `hidden_owner`.
- **Post chain (Task 5.8, decision 037).** `Post` (`src/render/post.cpp`, `shaders/post.slang`) replaces the blit: graph pass `post` (compute: log-luminance histogram + adapted auto exposure, then the bloom down/up chain on a half-size mip image), then `tonemap` (a full-screen draw into the sRGB target view; `hdr_capture` still copies the scene target for `readLastHdrCapture`). It runs when `RenderView::post.enabled` and the frame is lit (cvars `render.post`, `render.tonemap` none/reinhard/aces/neutral, `render.exposure.ev`, `render.exposure.auto`, `render.exposure.speed`, `render.bloom.strength`); other views are clamped and encoded as before. Without a vfs the blit pass remains. Stats: `render.post.active/frames/bloom_levels/auto_exposure/tonemap/bytes`, `gpu.pass.post.us`, `gpu.pass.tonemap.us`. `Renderer::readPostImage` reads the bloom level or the exposure for tests. The post images are recreated with the scene target.
- **GPU layer additions (Task 5.4a, decision 033).** `GpuImageDesc::layers` / `cube` (cube = 6 layers, square), seven extra formats appended to `GpuFormat` (R8Unorm, R16Float, Rg16Float, R32Float, Rg32Float, Rgba32Float, Rg11B10Float), and in `GpuDevice::Impl` (gpu_compute.cpp): `createComputePipeline`, `createImageView` (`GpuImageViewDesc`: mip range, layer range, 2D / 2D array / cube / cube array, format override on `mutableFormat` images) and `createSampler` (`GpuSamplerDesc`: filter, anisotropy, comparison). `GpuGraphicsPipelineDesc` has a static depth bias (constant, clamp, slope). Required device features grew by `depthBiasClamp`, `imageCubeArray`, `shaderStorageImageExtendedFormats`. Callers own views, samplers and pipelines and retire them with `Impl::defer`. Multi-layer images are filled by passes, not by `uploadToImage`. `stok/gpu/gpu_probe.hpp` (`gpuProbeComputeBuffer / ComputeImage / Cube / Depth`, shader `shaders/probe.slang`) are complete workloads for the real-GPU tests in tests/gpu/gpu_compute_tests.cpp, because tests cannot reach Vulkan.
- **Materials and per-draw data (Task 5.1, decision 030).** `MaterialDesc` (factors, `MaterialAlphaMode`, cutoff, double-sided, five `TextureHandle`s in `MaterialTextureSlot` order) is turned into a 96-byte `MaterialGpu` by `Renderer::createMaterial/updateMaterial/destroyMaterial` (`materialDesc`, `materialCount`); bad input (non-finite factors, cutoff outside 0..1, a destroyed texture) is refused with a message. `MeshDraw::material` replaces the old `baseColor`/`texture`/`alphaCutoff`/`doubleSided` fields (a null material is the default white one). Each frame slot has a mapped copy of the material array and of the per-draw array (`DrawGpu`: mvp, model, previous model, normal matrix, material index, flags); the mesh push constants are 32 bytes (addresses of draws, materials and vertices, draw index, view flags; asserted <= 128). Unset texture slots use the renderer's 1x1 fallbacks (white, flat normal), created with the renderer and not counted by `textureCount()`. `shaders/mesh.slang` reads the draw and material records, samples the base colour texture and discards below the cutoff for Mask materials; `render.debug_view=base_color` is today's unlit output (the same as `none` until 5.2). `AssetManager` loads all five material textures and keeps `MaterialRef::gpu()` in sync (`syncMaterials` at the end of `update()`); models made by `uploadModel` own one debug material per slot (`UploadedModel::materials`). Stats `render.materials`, `render.materialBufferBytes`, `render.drawBufferBytes`; Tracy zones `Renderer createMaterial/updateMaterial/destroyMaterial`, `prepare draws`. Tests: `Material: ...` in `tests/render/material_tests.cpp` (colour, refusals, stats, 10,000-op churn); the goldens and `fly_camera`, `scene_roundtrip`, `golden_models`, `golden_sponza` run with `render.debug_view=base_color`.
- **UI overlay (Task 2.12b, decision 022).** `RendererConfig::ui` (cvar `render.ui`) creates a Dear ImGui context (theme: `stok/render/ui_theme.hpp`, `applyUiTheme()`); `RenderView::ui` is called each frame between `NewFrame` and `Render` (cvar `render.ui_test_window` shows `drawUiTestWindow()`). The custom backend draws in the `ui` pass after the blit with `shaders/ui.slang` (vertex pulling from a per-frame-slot upload buffer, 16-bit indices, one scissor and push-constant block per draw, font atlas as a bindless texture) into a UNORM view of the target (the target is then created with MUTABLE_FORMAT and colour-attachment usage). Stats `render.ui`, `render.uiDraws`, `render.uiVertices`. Input reaches ImGui through `RenderView::uiInput` (Task 6.1, decision 040; the player does not set it). Golden `ui_320x200.png`; doctests `Ui: ...` and `Shutdown: ...` in `tests/render/ui_tests.cpp`.
- **Quality presets (Task 11.0, decision 091).** `render.quality` (low, medium, high, ultra; saved; default high) selects one column of `qualityPresetTable()` (`stok/render/quality.hpp`); the player calls `applyQualityPreset(cvars)` after loading engine.cfg, project.cfg and user.cfg, which clears the cvar layer `Preset` and writes the column into it, so every config file and `--set` override single values. `high` equals the code defaults; every Phase 11 feature adds a row (rows today: `render.shadow.size/.pcf/.atlas_size/.atlas_budget`, `render.max_anisotropy`, `render.bloom.strength`). Stat: run value `render.quality`; Tracy zone `applyQualityPreset`; log category `render`. Tests `Quality: ...` and `CVar: the preset layer ...`. The editor does not apply presets.
- **Motion vectors and jitter (Task 11.1, decision 092).** `RenderView::motionVectors` (cvar `render.motion_vectors`) makes a lit view write an RG16F velocity image (`MotionVectors`, `src/render/motion_vectors.*`, UV units, `uv_previous = uv - velocity`, jitter excluded) after the scene pass: compute pass `velocity` (`shaders/velocity_camera.slang` csCamera) reprojects the depth of every pixel with `RenderCamera::previousViewProjection`, then the graphics pass `velocity_objects` (`shaders/velocity.slang`, pipelines `pipeline.velocity[_double_sided]`, GREATER_OR_EQUAL, no depth write) draws the opaque and masked draws that move (`MeshDraw::previousModel` differs, skinned, view-model; GPU-culled ones are drawn from the CPU) with `SceneGpu::viewProjNoJitter/previousViewProj/viewModelNoJitter/viewModelPrevious`. The scene pass then stores depth. `RenderView::jitter` (cvar `render.jitter`) moves the camera and view-model projections by a Halton(2, 3) sub-pixel offset (16 phases, from the frame counter) where they enter `SceneGpu`. `DebugView::Velocity` (`velocity`) shows `(0.5 + px / 16, 0.5 + px / 16, 0.5)` raw in the scene target (pass `velocity_view`, a storage write; the HDR image has Storage usage). The player fills `previousViewProjection` for test scenes (last frame, or `TestScene::previousCamera`; test scene `motion`). Stats `render.motion.active/frames/objects/bytes`, `render.jitter.active/index`, passes `gpu.pass.velocity/velocity_objects/velocity_view.us`; Tracy zones `velocity pass`, `velocity objects pass`. Tests `Motion: ...` (exact pixel offsets with an orthographic camera), golden `motion_velocity_320x180.png` in ctest `golden_visuals` (`tests/golden/visuals_golden.py`, `--update`). Renderer pipelines: 39 (with TAA).
- **TAA (Task 11.2, decision 093).** `RenderView::taa` (cvar `render.taa`, default on, off in preset `low`; `render.taa.weight` = weight of the current frame, 0.1) turns on motion vectors and jitter and adds compute pass `taa` (`Taa`, `src/render/taa.*`, `shaders/taa.slang` csTaa) after the velocity passes: nearest-depth motion of a 3x3, Catmull-Rom history, YCoCg variance clipping, a blend weighted by 1/(1+luminance) after exposure, rounded to the nearest half float. Two RGBA16F histories at the output size ping-pong (`history[parity]` written from `history[1 - parity]`); the post chain reads the one just written: `PostChain` has `MAX_INPUTS = 3` inputs (0 = scene target, 1/2 = histories; `setInput`, the `input` index of `recordCompute/recordTonemap`). Resets (`render.taa.resets`): first TAA frame, resize, a frame without TAA, `RenderView::resetHistory`. Debug views other than `taa_rejection` and `shadow_atlas` turn TAA off; `DebugView::TaaRejection` shows red = clip amount, green = motion (8 px = 1), blue = history rejected (pass `taa_view`). Stats `render.taa.active/frames/resets/bytes`, `gpu.pass.taa/taa_view.us`; Tracy zone `taa pass`. Tests `Taa: ...` (converges to a 4x4 supersampled reference, no trail behind a moving cube, resets, a flat picture unchanged), goldens `taa_320x180.png`, `taa_rejection_320x180.png` (test scene `taa`).
- **Render scale and FSR 1 (Task 11.3, decision 094).** `RenderView::renderScale` (cvar `render.scale`, 0.5-1, default 1; presets low 0.67, medium 0.77) renders the scene at `sceneWidth x sceneHeight` (hdr, depth, Hi-Z, motion, scene/pre-pass/velocity viewports, jitter); the target, post chain, TAA histories and UI stay at the output size. `Renderer::Impl::applyScale` picks the size per frame (forced to 1 when the post chain is missing or for debug views other than none, shadow_atlas, render_scale) and recreates the target when it changes (`render.scale.changes`). With TAA, `taa.slang` reconstructs the output pixel from the jittered 3x3 input pixels (the jitter has 16 / scale^2 phases, 16..64); without TAA the compute pass `easu` (`Fsr`, `src/render/fsr.*`, `shaders/fsr.slang`, FidelityFX FSR 1 EASU/RCAS, MIT, license text at the top) writes an RGBA16F picture of the output size that the post chain reads as input 3 (`MAX_INPUTS = 4`). RCAS (`render.sharpness`, -1 = automatic: 0.9 when scaled else off, 0 = off, up to 1) runs after the tonemap: tonemap draws the sRGB LDR image `fsr_ldr`, pass `rcas` draws it sharpened into the target through its UNORM view (the target is mutable-format whenever a vfs exists). `DebugView::RenderScale` (`render_scale`, pass `render_scale`) draws a checker of the internal pixels instead of the upscaled picture. The Fsr images are created on demand. Stats `render.scale.permille/internalWidth/internalHeight/changes`, `render.fsr.easu/rcas/easuFrames/rcasFrames/bytes`, passes `gpu.pass.easu/render_scale/rcas.us`; Tracy zones `fsr upscale pass`, `fsr rcas pass`, `resize scene`. Pipelines 42 (3 eager: EASU, checker, RCAS), shader modules 18 (43 and 19 with Task 11.4). Tests `RenderScale: ...`, goldens `taa_scale067_320x180.png`, `easu_scale067_320x180.png`, `render_scale_view_320x180.png`.
- **Clustered lights (Task 11.4, decision 095).** `RenderView::clustered` (cvar `render.clustered`, default on in every preset) adds graph pass `light_clusters` (`LightClusters`, `src/render/light_clusters.*`, `shaders/light_clusters.slang`) before the scene pass: one thread per cluster of a 16x9x24 grid (tile from the jitter-free viewProjection, exponential depth slices between near/far taken from the viewProjection by `depthRange`; first slice from 0, last to infinity) tests each light's sphere (side planes plus the slice's depth slab) and writes up to 64 light indices (directional and unranged lights first, in every cluster). Counts and indices live per frame slot in video memory and reach the shaders by device address in `SceneGpu` (`clusterGrid/clusterParams/clusterCounts/clusterIndices`); `pbr.slang` loops over `clusterList[j]` instead of `i`. The frame shades up to `MAX_CLUSTERED_LIGHTS` = 1024 lights (the plain loop stays at `MAX_SHADED_LIGHTS` = 256); orthographic cameras and the unlit debug views use the plain loop. `DebugView::Clusters` forces the pass and draws a heat map (lights/32). Stats `render.clusters.active/frames/lights/entries/clustersLit/overflow/maxPerCluster/bytes` (counters read back two frames late), pass `gpu.pass.light_clusters.us`, Tracy zones `light clusters`, `prepare light clusters`; pipelines 43 (+`pipeline.light_clusters`), shader modules 19. Benchmark `many_lights` (test scene `many_lights`, 240 point lights). Tests `Clusters: ...` (tests/render/cluster_tests.cpp), golden `spheres_debug_clusters_256x256.png`, on/off pictures in golden_check.py.
- **Decals (Task 11.5, decision 096).** `RenderList::decals` (`RenderDecal`: model matrix of the unit box, material, tint, `fadeAngle`, `fadeDistance`, `normalStrength`; oldest first) are applied by the lit shader when `RenderView::decals` is on (cvar `render.decals`, default on in every preset; `render.decals.max` = 256 keeps the newest, `MAX_DECALS` = 1024). The renderer picks the newest `decalLimit`, drops those further than their fade distance from the camera and uploads one `DecalGpu` (176 B: world-to-decal matrix, axes, bounding sphere, tint, params) per decal behind the lights in the scene buffer (`SceneGpu::decalInfo/decalCounts/decalIndices/decals`). The pass `light_clusters` also builds up to 16 decal indices per cluster (sphere test) and runs when lights are clustered OR decals exist (`clusterGrid.w` is a bit mask: 1 lights, 2 decals); `pbr.slang` projects each listed decal along local -Z (the surface it sticks on has the normal +Z), fades by angle, depth edge and camera distance (70-100 %), and blends base colour, roughness, metallic and the reoriented normal map by `texture alpha * material alpha * tint alpha`. No decals on Blend materials, view-model draws, orthographic cameras and the unlit debug views. A decal without a material uses the built-in bullet hole (a 64x64 procedural colour and normal texture made on first use, so a scene without decals creates nothing and renders pixel-identical). `DebugView::Decals` forces the pass and shows decals per cluster as a heat map. Stats `render.decals.active/count/submitted/dropped/frames/shaded/droppedTotal` (CPU) and `.entries/clustersHit/overflow/maxPerCluster` (GPU counters, two frames late). No new pipeline or shader module. ECS side: component `Decal` (material guid, size, colour, fades, `serial` = spawn order; reflected, so scenes and prefabs save it), extracted by `SceneRuntime` sorted by serial (stat `runtime.extract.decals`); gameplay facade `spawnDecal(world, position, normal, size)` (`stok/game/gameplay.hpp`) keeps a pool of `render.decals.max` entities and reuses the oldest (stats `game.decals`, `game.decals.live`, `game.decals.reused`); fps_game's weapon leaves one on every hit on something without `Health`. Benchmark `many_decals` (960 decals, test scene `many_decals`), test scene `decals`. Tests `Decals: ...` (tests/render/decal_tests.cpp), goldens `decals_320x180.png`, `decals_debug_320x180.png`, equality with the cvar off and on without decals in golden_check.py.
- **GPU particles (Task 11.6, decision 097).** `engine/src/render/particles.{hpp,cpp}` and `shaders/particles.slang`. `RenderList::particles` (`RenderParticleEmitter`: id, effect index, model matrix, rate scale; at most `MAX_PARTICLE_EMITTERS`) and the effect table of `Renderer::setParticleEffects` (`ParticleEffect`: additive, rate, burst, lifetime/speed ranges, cone, size, two colours, gravity, drag, softness, spin, stretch; at most `MAX_PARTICLE_EFFECTS`) drive a pool of `render.particles.max` particles (64..131072) in video memory with a free list and an alive list. Graph pass `particles_sim` (compute `csEmit`, `csSim`, `csCompact`) and pass `particles` (one indirect draw of billboards or streaks into the HDR target after the opaque scene, depth read-only, soft fade against the scene depth, premultiplied alpha or additive blend). The pool is created lazily when the first emitter shows up (a scene without emitters is pixel-identical and creates nothing); lit perspective views only; the random numbers are a hash of (emitter id, spawn index), so `--fixed-dt` runs repeat. CPU side: a rate accumulator per emitter id, a burst when an id first appears, and a model of the alive count (exact for equal lifetimes) compared with the GPU's counters (two frames late). Cvars `render.particles` (default true in every preset) and `render.particles.max`; debug view `particles` (quad overdraw in flat orange, runs the passes itself); GPU timings `particles_sim` and `particles`; stats `render.particles.active/created/emitters/effects/capacity/alive/expected/free/dropped/spawned/requested/capped/frames/spawnedTotal/bytes`. Data: `ParticleLibrary` (`stok/game/particle_library.hpp`, own `TypeRegistry`, a `DataStore` on `project://particles`, `ParticleEffectData` = the JSON fields with defaults, effects sorted by name; stats `particles.effects`, `particles.library.errors`); the player turns it into the renderer's table and `SceneRuntime::setParticleEffectNames` when `version()` changes. ECS: component `ParticleEmitter` (`effect` name, `rateScale`, `serial`; reflected, 25 components now) extracted by `SceneRuntime` (id = entity index with bit 31 set, or the effect's own serial; stat `runtime.extract.particles`); gameplay facade `spawnEffect(world, name, position, direction, seconds)` makes an emitter entity pointing along `direction` that `Gameplay::tick` removes after `seconds` (at most 128 live, oldest removed; stats `game.effects`, `game.effects.live`); fps_game's weapon fires `muzzle_flash` and `impact_sparks` (projects/fps_game/particles). Test scenes `particles` and `many_particles`, benchmark `many_particles`. Tests `Particles: ...` and `Particle library: ...` (tests/render/particle_tests.cpp), gameplay and runtime tests, goldens `particles_320x180.png` and `particles_debug_320x180.png`, equality with the cvar on and off without emitters in golden_check.py.
- **Images:** `ImageRgba8`, `writePng` / `readPng` (stb, PNG only, real paths), `compareImages(actual, expected, {channelTolerance, maxDifferentFraction})`, `makeDiffImage`.
- **Golden compare tool:** `stok_golden_compare ACTUAL.png EXPECTED.png [--tolerance N] [--max-diff-fraction F] [--diff OUT.png]`. A pixel differs if any channel (alpha included)
  is off by more than N; the images match if the same size and at most the fraction F of the pixels differ. Prints one summary line. Exit 0 match, 1 mismatch (also: different size), 2 usage error or unreadable file.
  `--diff` writes a picture with the differing pixels red over a darkened expected image.
- **Adding a golden test:** render with `stok_player --headless --screenshot out.png --frames N --set ...` (or `Renderer` in a doctest), look at the PNG, commit it as `tests/golden/<name>.png`,
  and compare with the tool; use a tolerance when the image has anything but flat colour (other GPUs round differently). `tests/golden/golden_check.py` is the template.

## Job system (`stok/core/jobs.hpp`)

A thread pool on enkiTS (private; no enkiTS type is in a public header). `JobSystem(threadCount)` runs jobs on `threadCount`
threads in total (0 = all hardware threads: one worker per hardware thread minus one, and the calling thread), and the thread that
waits helps run jobs. `parallelFor(count, batchSize, fn(begin, end, threadIndex))` visits `[0, count)` exactly once and returns when
done; a `JobGroup` is the "counter you can wait on": `run(job)`, async `parallelFor`, `wait()`, `isDone()`, `pending()`, and its
destructor waits so a job can never outlive what it uses. Facts to know:

- `batchSize` is a **grain-size hint**, not a guarantee: enkiTS may split ranges smaller (a test caught the opposite assumption).
  Only "disjoint and covering `[0, count)`" is promised. `threadIndex < threadCount()` is for per-thread scratch data.
- Submit and wait only from the creating thread or from inside a job; any other thread is a `STOK_VERIFY` failure and the work runs
  inline on the caller. A job may start jobs and wait for them (nested `parallelFor` is tested to three levels), but only for its own.
- **Single-thread fallback:** cvar `jobs.single_threaded` (or `setSingleThreaded`) runs everything inline, in order, on the caller,
  with exact batch sizes. Threaded and single-threaded results must be identical; the tests compare them for many sizes.
  `jobs.threads` (read-only, 0 = automatic) sets the thread count at startup.
- Stats in the player's stats file: `jobs.threads`, `jobs.parallelForCalls`, `jobs.jobsRun`, `jobs.batches`. Each batch is a Tracy
  zone ("job batch"), so a connected profiler shows which threads ran what.
- **ThreadSanitizer is not available** with MSVC (docs/ENVIRONMENT.md), so the "TSan clean" criterion of Task 1.6 is open: it needs a Linux CI
  job or a 🧑 run elsewhere (decision 007). What stands in for it here: exact-once visitation checked per index, threaded == single-threaded
  results, a rendezvous test that only passes if ranges truly overlap on two threads, nested/stress tests (1000 random iterations),
  all repeated 30 times under ASan and in release without a failure.

**Measured speed-up** (`stok_jobs_benchmark --items 1000000 --repeat 5`, `dev` build, Ryzen 5 3600: 6 cores / 12 threads; median ms;
the `release` build gave 8.2x for the heavy and 5.2x for the light workload at 12 threads):

| Workload | plain loop | jobs, 1 thread | 2 | 4 | 6 | 8 | 12 threads | best speed-up |
|---|---|---|---|---|---|---|---|---|
| light, 4 integer rounds/item | 3.70 | 3.57 | 1.85 | 1.06 | 0.81 | 0.65 | 0.66 | 5.7x at 8 threads |
| heavy, 200 rounds/item | 316.9 | 304.6 | 164.8 | 90.2 | 60.8 | 46.2 | 35.4 | 9.0x at 12 threads |

Read this honestly: the heavy workload scales almost linearly up to the 6 physical cores (87% efficiency at 6) and gains a further
~1.7x from the second hardware thread per core; the light workload is limited by memory bandwidth and scheduling overhead, and
12 threads are no faster than 8. The inline single-thread mode is 0.74x of a plain loop on the light workload (a `std::function` call
per range), about equal on the heavy one. Every threaded result was verified equal to the plain loop.

## Console variables and config files (`stok/core/cvar.hpp`)

A cvar is a named, typed setting (`bool`, `int64_t`, `double`, `std::string`) registered once and readable from any
thread: `static auto vsync = CVarRegistry::global().add("r.vsync", true, "description", CVAR_SAVED);`, then `vsync.get()`.
Names are lowercase and dot-separated (`r.vsync`, `input.mouse_sensitivity`); an invalid or duplicate name is a
`STOK_VERIFY` failure. `CVAR_SAVED` cvars are written to the user config, `CVAR_READ_ONLY` ones reject runtime changes
(config files may still set them), and an optional validator can reject values.

**Layers**, lowest to highest priority; the effective value is the highest layer that has one:

| Layer | Source |
|---|---|
| code default | the value passed to `add()` |
| `Preset` | the quality preset (`render.quality`, Task 11.0): `applyQualityPreset` in `stok/render/quality.hpp` fills it from a table after the config files are loaded; `saveFile` treats it like the engine and project layers |
| `Engine` | `engine://config/engine.cfg` |
| `Project` | `project://config/project.cfg` |
| `User` | `user://user.cfg` |
| `Runtime` | `--set name=value`, `--log-level`, `CVar::set()` |

**Config file format:** one `name = value` per line; `#` starts a comment (not inside quotes); strings may be quoted with
`\\ \" \n \t` escapes; bools accept `true/false/1/0/on/off/yes/no`; a UTF-8 BOM and CRLF are fine. Unknown names, wrong types and
malformed lines are collected as `file:line: message` errors; loading continues, and the player logs each as a warning
(a bad config never stops the game). `saveFile()` writes only `CVAR_SAVED` cvars whose value differs from what the
engine and project layers give, so the user file contains only what the user changed; it is written via a temp file and rename.
Change callbacks (`CVar::onChange`) fire only when the effective value changes and run without the registry lock.
Built in: `log.level` (string, saved) sets the minimum level of every log category.

## Profiling (`stok/core/profile.hpp`)

`STOK_PROFILE_ZONE("name")` times the rest of the enclosing scope (one per scope, name must be a literal) and
`STOK_PROFILE_FRAME()` marks a frame boundary. They are Tracy zones when the `STOK_TRACY` CMake option is ON (`dev`)
and compile to nothing when OFF (`debug`, `release`; the Tracy DLL is not even linked). Tracy runs in on-demand
mode: it records only while a profiler is connected. The Tracy viewer is not installed here (docs/ENVIRONMENT.md);
vcpkg's `tracy[gui-tools]` feature can build it. Zones exist in `Project::load`, `InputScript::load`, `Window::pollEvents`, GPU device create/destroy,
`FrameStats::writeJson` and the player's frame loop; every new system adds its own (CLAUDE.md rule 9).
The stats file records `run.tracy` (true when the client is compiled in). `installCrashHandler()` chains to the
handler that was installed before it (Tracy's), so both work.

## Event bus (`stok/core/event_bus.hpp`, Task 4.6)

`EventBus` is a typed publish/subscribe bus in `core` (physics, audio and script depend on core only). `subscribe<T>(handler)` returns an RAII
`Subscription` (the handler lives until it is destroyed or `reset()`; it may outlive the bus). `publish(event)` runs the handlers of that type at once,
in subscription order; `enqueue(event)` stores the event until `flush()`, which delivers the queued events in order (events queued by handlers during a
flush wait for the next one). Unsubscribing is safe at any time, also inside a handler: a handler removed mid-dispatch is not called again, a handler
added mid-dispatch first sees the next event. Single-threaded. Each `World` owns one bus (`world.events()`): it flushes after every stage, and
`World::destroy` publishes `EntityDestroyed{entity}` immediately, while the entity and its components are still alive (a parent's event before its
children's). Stats `events.published`, `.delivered`, `.flushes`, `.queued_now`, `.subscriptions` (published through `World::publishStats`); log category
`core`; Tracy zone `EventBus::flush`.

## World and stages (`stok/scene/world.hpp`, Task 4.1, decisions 026 and 027)

`World` owns the `entt::registry` (reachable through `registry()`; EnTT is a public dependency) and a schedule of named systems in five stages:
`PreSimulation`, `Physics`, `PostSimulation` (fixed tick, `runFixedTick(tickSeconds)`) and `Presentation`, `Extraction` (every rendered frame,
`runFrame(dt, alpha)`). The stage decides when a system runs; within a stage systems run in the order they were added, and a duplicate name in a stage is
refused. `create()`/`destroy()` keep the entity counters. The player calls `runFixedTick` once per `step.ticks` and `runFrame` once per frame.
Every stage and system has a Tracy zone (`STOK_PROFILE_ZONE_DYNAMIC`); stats: `scene.entities`, `.entities_created`, `.entities_destroyed`, `.ticks`,
`.frames`, `scene.stage.<name>.us` and `.systems`. Log category `scene`. `scene` includes only `core`; the `runtime` module (4.3b) connects it to render/asset.

### Transforms and hierarchy (`stok/scene/components.hpp`, `transform.hpp`, Task 4.2)

Components `Name`, `IdComponent` (GUID), `Transform` (local position, quaternion, scale), `WorldTransform` (`world`, `previous`, and the `applied`
local transform it was computed from), `Hierarchy` (parent, first child, next/prev sibling) and the tags `Static` and `TransformDirty`.
`setParent(world, child, parent, keepWorld)` links the child as the FIRST child of the parent, refuses cycles and dead entities, and with
`keepWorld` rewrites the local transform so the world transform stays. `World::destroy` unlinks an entity and destroys its subtree.
`registerTransformSystems(world)` adds `transform_snapshot` (PreSimulation: `previous = world`), `transform_update` (PostSimulation) and
`transform_update_frame` (Extraction, catches what Presentation systems moved). Nothing has to be marked dirty by hand: the update compares each
non-static `Transform` with `WorldTransform::applied`, then recomputes dirty entities top-down with their whole subtree (a dirty descendant of a dirty
entity is not done twice). Static entities are not watched but follow a moving parent. Stat `scene.transforms.updated` (total recomputed matrices).
Measured (dev, 100k entities as 1000 chains of 100): first update about 26 ms, unchanged frame about 3 ms (the change scan), one subtree of 100 about 3 ms.

### The render list (`stok/render/renderer.hpp`, Task 4.3a)

`RenderView::list` is a `RenderList`: a `RenderCamera` (`viewProjection`, `previousViewProjection`), the `MeshDraw` span (each with `previousModel` and
`flags` from `DrawFlags`: owner-only, hidden-from-owner, shadow-only, casts-shadow) and a span of `RenderLight` (directional/point/spot; counted in
`render.lights`, not shaded before Phase 5). The colour pass skips shadow-only draws; the owner flags are stored but ignored until a first-person view
exists. Quads and the UI callback stay on `RenderView`. The renderer sees no entities: the `runtime` extraction (4.3b) and hand-made scenes fill the list.

### The runtime module (`stok/runtime/scene_runtime.hpp`, Task 4.3b, decision 026)

`SceneRuntime(world, assets)` is the only place where the world meets the renderer. `install()` registers the transform systems and two more:
Presentation `resolve_models` (every `MeshRenderer` gets a `ModelRef` from the `AssetManager`, kept in a runtime-only `ModelBinding` component; a
changed GUID is resolved again, a removed `MeshRenderer` releases its model) and Extraction `build_render_list` (one `MeshDraw` per draw of each model:
world matrix interpolated by `alpha` with `interpolateWorld` (position/scale lerp, rotation slerp) times the draw's own matrix, `previousModel` from the
tick start, flags from `MeshRenderer`; the first active `CameraComponent` gives `RenderCamera` from its un-interpolated world matrix, with the
previous frame's matrix as `previousViewProjection`; `LightComponent`s give `RenderLight`s). While a model loads, or if it fails, the asset
manager's fallback cube is drawn. Stats: `runtime.extract.draws`, `.lights`, `.us`, `runtime.renderers`, `runtime.models.resolved`. Log category `runtime`.
Components `MeshRenderer`, `CameraComponent`, `LightComponent` live in `scene` (`components.hpp`); their names carry the suffix because `stok::Camera`
(render) and `stok::LightType` (render) exist. The player's `render.debug_model` (with materials) is now a model entity plus a camera entity; the fly
camera is a Presentation system (`fly_camera`) that writes the camera entity's `Transform`. The palette model (`render.model_materials=false`) and
test scenes still fill the render list by hand.

### Physics in the world (`stok/runtime/physics_runtime.hpp`, Task 9.1, decision 067)

- **Components:** `Collider` (shape box/sphere/capsule, sizes, layer, surface, `trigger`, `contactEvents`, `enterEvent`/`exitEvent`) and `RigidBody` (kind, mass, friction, restitution, damping, gravityFactor) in `stok/scene/components.hpp`. A Collider alone is static (trigger: kinematic, layer "trigger"); a RigidBody picks dynamic/kinematic.
- **Systems:** `PhysicsRuntime` (the player makes one for every run) adds PreSimulation `physics_create` (bodies for new Colliders, destroys those of lost Colliders or dead entities) and Physics `physics_step` (kinematic poses pushed with `moveKinematic`, `step(dt)`, awake dynamic bodies written to `Transform`, trigger events published as `PhysicsTriggerEvent`; the player forwards them as `GameEvent` with the entering entity as subject).
- **Queries:** `PhysicsRuntime::raycast` (solid layers only) is the façade's raycast backend; `game::RayHit` carries the entity and the surface name.
- **Observability:** log category `physics.runtime`, Tracy zones `PhysicsRuntime::createBodies/step/raycast`, stats `physics.*` and `physics.runtime.{bodiesCreated,bodiesDestroyed,poseWrites,kinematicPushes,triggerEvents,raycasts}`.
- **Test:** ctest `physics_world_scenario` (dropped crate rests at y = 0.5, collider-only crate stays, fps_game `RayProbe` hits the ground 3 m down, a trigger's enterEvent reaches the alarm handler, bit-identical second run).

### The player (`stok/runtime/player_runtime.hpp`, Task 9.2, decision 068)

- **Components:** `CharacterController` (walk/run/crouch speed, jumpHeight, capsule size, stepHeight, slope, `playerControlled`; Transform position = feet) and `PlayerCamera` (next to a `CameraComponent`: mode first/third person, `follow` name, arm length, shoulder offset). A scene with a `PlayerCamera` does not get the fly camera.
- **Input:** the player loads `project://config/input.json` into an `ActionMap` (contexts `gameplay`, `menu`) and updates one `ActionState` per rendered frame, after the scripted/real input of the frame; the first tick after an edge gets it through `PlayerRuntime::setTickInput` (jump uses `tickPressed`). No input.json: no actions, the player stands still.
- **Systems:** `PlayerRuntime` adds PreSimulation `player_create` (physics characters for new CharacterControllers), Physics `player_move` (Move/Run/Crouch/Jump relative to the rig's yaw, feet written back to Transform) and Presentation `player_camera` (rig update once per frame: Look action x `input.mouse_sensitivity`, `input.invert_y`, eyes 0.2 m below the capsule top; writes the camera's Transform and `fovY` from `camera.fov`, `viewModelFovY` untouched; turns the character entity to the yaw). Look sign: mouse right turns right, mouse up looks up.
- **Cvars (saved):** `input.mouse_sensitivity` (multiplies the map's Look scale), `input.invert_y`, `camera.fov` (degrees, default 75).
- **Facade:** `actionDown/Pressed/Released(world, name)`, `actionAxis`, `actionAxis2`, `lookAngles` (read as zero without the program's ActionState / look backend).
- **Observability:** log category `player`, Tracy zones `PlayerRuntime::createCharacters/move/updateCamera`, stats `player.characters/.charactersCreated/.charactersDestroyed/.moveUpdates/.jumps/.cameraUpdates`, `input.actionUpdates/.actionPresses`, `camera.*` (the rig).
- **Test:** ctest `player_character_scenario` (walk, strafe, step with and without a jump, ledge standing vs crouching, mouse look, sensitivity, invert, fov, determinism).
- **Audio (Task 9.3, decision 069):** `AudioRuntime` (`stok/runtime/audio_runtime.hpp`) owns the `AudioMixer` (48 kHz, 32 voices) with buses `music/sfx/ui` under `master`, loads `project://sounds/sounds.json` (`buses`, `sounds` as .wav/.ogg, `events`, `footsteps {stride, runStride}`; missing = silent project, non-JSON = exit 3, a broken sound = warning), adds Presentation `audio_listener` (listener = first active camera) and is the façade sound backend (`play(name, pos)`: event, else sound on `sfx`, else counted unknown). The device opens only when not headless and without `--audio-dump`; otherwise `renderOffline(dt)` runs every frame and `--audio-dump FILE.wav` writes the stream of any run (deterministic). `PlayerRuntime::setFootsteps` fires `footstep.<surface>` (else `.default`) by walked distance while grounded. Cvars (saved, 0..1): `audio.volume.master/.music/.sfx/.ui`. Stats `audio.*` (mixer) and `audio.runtime.soundsLoaded/.soundFailures/.events/.played/.unknown/.footsteps/.listenerUpdates/.offlineFrames`, `player.footsteps`; log category `audio.runtime`. Test: ctest `audio_runtime_scenario` (footstep times, module sounds at their logged times, bus 0 silent, master 0 exactly silent, bad volume exit 2, missing/broken tables, determinism) and `tests/runtime/audio_runtime_tests.cpp`.
- **Animation in the world (Task 9.4, decision 070):** the `Animator` component (`AnimatorComponent` in C++: `controller`, `clip`, `speed`) next to a `MeshRenderer`; `AnimationRuntime` (`stok/runtime/animation_runtime.hpp`, Presentation `animate`) waits for the model's `skinModel()`, builds skeleton/clips (`makeSkeleton/makeClips` with the controller's clip events) and an `stok::Animator`, updates it by `dt*speed` (first update = pose at t = 0) and fills the runtime-only `SkinPose` that `build_render_list` hands to the draw (`skinMatrices`, `skinJointCount`). Controller: `project://anim/<name>.json` with `parameters` (float/bool/trigger), `layers` (states, transitions, conditions) and `events` (`clip`, `time`, `name`); none = loop `clip` or the first clip. Clip events publish `AnimationEventFired{entity,name,clip}`; the player forwards them to the module with `emit(name, entity)`. Façade `setAnimFloat/setAnimBool/triggerAnim` fill `AnimatorInput`, applied before the update. Stats `anim.updates/.clipSamples/.jointsEvaluated/.events/.transitions`, `anim.runtime.animators/.created/.failed/.inputsApplied/.inputsRejected`; log category `anim.runtime`. Tests: `tests/runtime/animation_runtime_tests.cpp`, ctest `anim_events_scenario`, `golden_enemy_pose`.
- **Game UI (Task 9.5, decision 071):** `UiRuntime` (`stok/runtime/ui_runtime.hpp`) wraps RmlUi 6.3: documents `project://ui/<name>.rml` (+ `.rcss`, PNG images), fonts from `project://ui/fonts`, input from `InputState` (pointer scaled by target/window size), hot reload of changed files, remembered values (`setText`, `setValue` as width %). It fills a `UiLayer` (`stok/render/ui_layer.hpp`) that `RenderView::uiLayer` hands to the renderer; `RendererConfig::uiLayer` adds the graph pass `ui_rml` before the ImGui `ui` pass (same pipeline, straight alpha; RmlUi's premultiplied data is converted on the CPU). The player creates it with `--project`, sets the façade's `UiBackend` (`uiShow/uiHide/uiSetText/uiSetValue`) and applies cvar `ui.scale`. fps_game's HUD (`ui/hud.rml`, `hud.rcss`, system `hud`, data `hud.json`) uses only the façade. Stats `ui.documents/.shown/.draws/.vertices/.textures/.reloads/.failures/.valuesSet/.missingElements`, `render.uiLayerDraws/.uiLayerVertices`, `game.ui_calls`, pass timing `gpu.pass.ui_rml.us`; log category `ui`. Tests: `tests/runtime/ui_runtime_tests.cpp`, ctest `golden_hud`.
- **Navigation and enemies (Task 9.9, decision 075):** `runtime/nav_runtime.hpp` `NavRuntime` (Physics-stage system `nav_agents`) builds one navmesh from the static box colliders (rebuilt when their signature changes; not cached on disk) and drives a `NavCrowd` agent for every entity with `NavAgent + CharacterController`; the player feeds `NavAgent.velocity` to non-player characters. Façade: `navMoveTo`, `navStop`, `navPath` (`NavRoute`). fps_game: components `Enemy`, `Waypoint`, `CoverPoint`, data `data/enemy.json` (`EnemyData`), PostSimulation system `enemy_ai` (patrol, investigate, chase, attack, cover, dead). Log category `nav.runtime`, Tracy zones `NavRuntime::update/buildMesh`, stats `nav.*` and `navcrowd.*`, `game.navPaths`. Test: ctest `enemy_scenario`. `runtime` may include `nav`.
- **Folder export (Task 9.11, decision 077):** `stok_cooker export --project P --out DIR [--bin BINDIR]` cooks the project, then copies the player, DLLs, game module, `engine_assets`, `shaders` (from `--bin`, default the cooker's own folder: run the release cooker for a release export) and `game/` (`.stokproj`, data, ui, config, scenes, sounds, anim, `.cache/cooked`; no `assets/`, no `code/`) into DIR, plus `stok_launch.txt` ("game"): a player started without `--project` opens the project that file names (relative to the exe). The user dir stays `%APPDATA%\Stokbrot\<project>`. Test: ctest `export_scenario`.
- **Level, ambush, objective (Task 9.10, decision 076):** `projects/fps_game/scenes/level.scene` and `main_menu.scene` (level + `main_menu_marker`) come from `tools/make_fps_level.py`. fps_game adds `Enemy.group/.dormant`, `data/spawn_table.json` waves, `data/objective.json` (`ObjectiveData`, HUD line per step), PostSimulation system `objective` (progress `objective`, `ambush_clock`, `waves_done`; events `alarm.start`, `level.exit`, `game.end`), the dead screen (`ui/dead.rml`, verbs `retry`/`restart`) and the saves "start", "checkpoint", "end". Dead enemies lose their `CharacterController`. Test: ctest `level_scenario`.
- **Weapon (Task 9.8, decision 074):** fps_game component `Weapon` (on the player entity; magazine, reserve, cooldown, reload, recoil kick still on the look, hit marker, counters) and data file `project://data/weapon.json` (`fps_game.WeaponData`: damage, fireRate, magazine, reserve, reloadTime, range, spread, recoilPitch/Yaw/Recovery). PostSimulation system `weapon`: `Fire` held shoots at `fireRate` from the `PlayerCamera` entity along `lookAngles` (+ deterministic spread from a seed in the component), `Reload` or an empty magazine reloads, a hit on `Health` subtracts damage, emits `weapon.hit` / `entity.died`, shows the hit marker (HUD element `hitmarker`) and plays `impact.<surface>` plus a short-lived point-light flash; the camera kicks by `recoilPitch/Yaw x cvar game.recoil_scale` through façade `kickLook` (`PlayerRuntime::addLook`) and recovers at `recoilRecovery` rad/s; an entity named `view_model` jumps back with each shot and sinks while reloading. Façade additions: `kickLook`, `raycast(..., ignore)` (the shooter's own capsule; `PlayerRuntime::characterBodyOf`). The player now registers the physics surfaces default/stone/metal/flesh/wood/dirt. HUD ammo shows `mag / reserve` (or `reloading`) when the player has a Weapon. Test: `weapon_scenario`.
- **Save games (Task 9.7, decision 073):** `runtime/save_game.hpp` `SaveGame` writes `user://saves/<slot>.save` (JSON: `format`, `version` = `SAVE_VERSION`, `slot`, `time`, `level`, `progress` key/value text, `scene` = the normal scene text of the entities that carry the `Saved` tag, subtree rules as in scene files). Load destroys the current `Saved` entities, creates the saved ones with their GUIDs and is all or nothing (a copy of the old ones is put back on a bad scene); older versions go through `migrateSaveText` (one step per version, v0 = entities at top level + `state`), newer, foreign or broken files are refused with a message naming the file. Façade: `saveGame/loadGame/hasSave/setProgress/progress` (SystemBackend `saveGame/loadGame/hasSave` set by the player; `loadGame` emits `game.loaded`); cvar `game.load_slot` loads a slot at start. fps_game saves on the `checkpoint` event and the main menu Continue loads it. Stats `save.saves/.loads/.refused/.migrations/.entities_saved/.entities_loaded`, log category `save`. Tests: `save_scenario`, `SaveGame:` doctests.
- **Settings and menus (Task 9.6, decision 072):** `window.display_mode/.width/.height` cvars drive `Window::setDisplayMode/setSize` live; `UiRuntime::takeEvents()` returns clicks on `data-event` elements; `ActionMap::rebindButton/resetBindings/overridesJson/applyOverrides` (`user://input.json`); the façade `SystemBackend` (set by the player: `uiEvents`, `setting/setSetting` on the User cvar layer, `saveSettings` -> `user://user.cfg` + `input.json`, `setMenuOpen`, `quitGame`, `beginRebind`) lets fps_game's `menu` system (Presentation stage) run the main menu (`game.start_menu`), pause (action `Pause`), settings and end screen (`game.end`). An open menu zeroes the fixed ticks. Stats `ui.events`, `input.rebinds`, `menu.saves`, `game.system_calls`. Tests: `menu_scenario`, `golden_menu`.

### Reflection (`stok/scene/reflection.hpp`, Task 4.4, decision 027)

`TypeRegistry` describes components for scene files, the inspector and scripts: `registerComponent<T>("game.Name").field("x", &T::x).range(0, 10).tooltip("...")`.
Field types are a closed set: bool, integers (as int64), float, vec3, quat, vec4 (colour), string, Guid, Entity (a reference, saved as a GUID) and enums
(`enumNames` right after the field; the value is the index). Attributes follow their field: `displayName`, `tooltip`, `range`, `step`, `hidden`,
`readOnly`, `assetType`, `asColor`. A duplicate or empty component name, an unsupported member type, a field registered twice and an attribute without a
field are refused: nothing is added, a message goes to the log (category `scene`) and to `errors()`. `getField` / `setField` read and write a field of a live
entity as a `FieldValue`; a write with the wrong type, a value outside the range, an enum index outside the names, a read-only field, a dead entity or a
missing component is refused with a message and changes nothing. Each `ComponentInfo` also has type-erased `has/add/remove/get` for generic code.
`registerBuiltinComponents` registers Name, Id, Transform, MeshRenderer, Camera, Light and the tag Static (not Hierarchy, WorldTransform or TransformDirty:
those are derived data; the hierarchy is saved as a parent reference). Stats: `scene.reflection.components`, `.fields`, `.refused` (`publishStats`).

### Scene files (`stok/scene/serialization.hpp`, Task 4.5a, decision 028)

`saveSceneToString/File(world, registry, include)` and `loadSceneFromString/File(world, registry, ..., SceneLoadOptions, ...)` are driven only by the
`TypeRegistry`. File: `{"format":"stok.scene","version":1,"entities":[{"id":GUID,"parent":GUID|null,"index":N,"components":{"Name":{field:value}}}]}`.
Entities are sorted by GUID, components by name, all fields are written (floats shortest round-trip, null Guid as JSON null, enums by name, entity
references as GUID strings), so a second save is byte-identical. `Id` is the entity's `"id"` and never appears under `components`; `Hierarchy` is the
`parent` plus `index` (sibling order). Components the registry does not know are kept as raw JSON in `UnknownComponents` and written back unchanged.
A load error (bad version, unknown field, wrong type, dangling reference, duplicate id) rolls back every entity the load created and names file, entity,
component and field. `SceneLoadOptions{freshIds, parent}` loads under a parent with new GUIDs (used by prefabs, 4.5b). The save goes to a temp file and is
renamed. Stats: `scene.file.saves/.loads/.load_failures/.entities_saved/.entities_loaded`. The player loads `--scene` or the project's `startScene`.
A reference to an entity that is not saved (left out by the `include` filter, or outside a prefab's subtree) is written as null.

Prefabs (Task 4.5b): a `.prefab` is the same format with exactly one root. `savePrefabToFile(world, registry, root, path)` writes the root (without its
parent) and its descendants; `instantiatePrefabFromFile(world, registry, path, parent, &root)` loads it with fresh GUIDs, references inside it remapped,
under `parent`; a file with no or several roots fails and creates nothing. Nested prefabs and per-instance overrides come later.
Game components (Task 4.7): `projects/fps_game/code/` is the static library `fps_game_components` (public engine headers only, `fps_game::registerComponents`
registers `fps_game.Health{current, max}` with ranges). Tests link it; the plain player does not, and keeps the component as an unknown one, so its re-save
is the same file (`tests/scene/game_component_tests.cpp`, and the Health on the crate in `scene_roundtrip`). Phase 8 loads such a library as the game module.
`tests/scene_roundtrip.py` is the "done when" run: a scene built in code is saved, a new player process loads, renders and re-saves it (`--save-scene`),
a second one does it again; the files are byte-identical and the screenshot matches `tests/golden/scene_roundtrip_160x120.png`.

## Animation (`stok/anim/`, Task 7.8a, decision 053)

- `Skeleton` (names, parents with parent < child, bind pose, inverse bind; `skinMatrices(local)` = model * inverseBind), `AnimationClip` (per-joint TRS key tracks, `sample`, events via `eventsBetween`), `blendPoses`, `applyLayer` (Override / Additive, `AnimationMask::subtree`).
- `Animator`: layers of state machines over parameters (Float/Bool/Trigger), crossfades (a new transition during a fade freezes the blended pose), exit times, events across loop wraps. `update(dt)` rejects dt <= 0 or > 1. Log category `anim`, Tracy zone `Animator::update`, stats `anim.updates/clipSamples/jointsEvaluated/events/transitions`.
- glTF cooking (7.8b) is described with the model payload above.
- GPU scene (10.2, decision 081, `render/geometry_arena.*`): cvar `render.gpu_scene` keeps a persistent per-slot instance table (`DrawGpu`, 192 bytes) and writes only changed records; all mesh vertices/indices live in 32 MiB arena chunks (blocks freed after the frames in flight). Stats `render.instances.*`, `render.meshArena.*`.
- Frustum culling (10.3a, decision 082): `render.cull` skips colour-pass draws whose mesh box is outside the camera frustum (mesh bounds from createMesh); stats `render.visible/.culled`.
- GPU culling (10.3b, decision 083, `render/gpu_culling.*`, `shaders/cull.slang`): cvar `render.gpu_cull`; graph pass `cull` (compute) fills one indirect command list per (index buffer, doubleSided) bucket from a per-slot `CullSource` table; depth pre-pass and lit pass draw buckets with `vkCmdDrawIndexedIndirectCount`. Skinned, view-model, blend draws and shadow casters stay on the CPU path. Stats `render.gpuCull.instances/.visible/.buckets/.bytes`. Required device features: `multiDrawIndirect`, `drawIndirectCount`.
- Hi-Z occlusion culling (10.4, decision 084, `render/hiz.*`, `shaders/hiz.slang`, `shaders/cull.slang` `csCullOcclude`): cvar `render.occlusion`; graph passes `cull` (reuse last frame's visible set), `depth_prepass`, `hiz` (R32F depth pyramid), `cull_occlude` (test the rest against it, list 1), `depth_prepass2`; the lit pass draws both lists. Stats `render.occlusion`, `render.occlusion.occluded`, `render.occlusion.pyramidBytes`.
- Frame limiter (10.10, decision 090): cvar `render.max_fps` in the player loop (sleep, then spin the last 1.5 ms), stats `render.limiter.*`; `render.pipelines.createdInFrame` (10.9, decision 089) is 0 per frame.
- Meshlets (10.6, decision 086, `render/meshlets.*`, `shaders/meshlet_task.slang`, `shaders/meshlet_mesh.slang`): cvar `render.meshlets` (default off), needs VK_EXT_mesh_shader and the depth pre-pass, else the indexed indirect draws; pipelines created on first use. Stats `render.meshlets*`.
- Level of detail (10.5, decision 085, `MeshDraw::lods`, `Renderer::Impl::prepareDraws`): the colour pass picks the coarsest cooked level within `2^render.lod_bias` pixels of error (`render.lod_force` overrides); shadows, skinned and view-model draws stay at level 0. Stats `render.lod.triangles`, `.triangles0`, `.reduced`.
- GPU skinning (7.8c, decision 055, `render/skinning.*`, `shaders/skin.slang`): `MeshData::skin` makes a mesh skinnable; `MeshDraw::skinMatrices` + `skinJointCount` (<= 256) deform it in the graph pass `skin` (compute, before ibl) into a per-frame vertex copy that every later pass pulls from. Draws sharing mesh and palette pointer share the copy. Stats `render.skin.instances/vertices/joints/bytes`; test scene `skinned` with golden `skinned_320x180.png`.

## Audio (`stok/audio/`, `stok/platform/audio_output.hpp`, Task 7.9, decision 056)

- `AudioMixer` (module `audio`, `core` only): `addSound` (decoded `SoundData`, `decodeWav`), a bus tree under `master` (`addBus`, `setBusVolume`, `setBusMuted`; a voice's gain is the product up the tree), `play` / `stop` / `setVoicePosition` / `setVoiceVolume` on `VoiceId`s (generation checked: a stale id is refused), `defineEvent` / `postEvent` (a list of sounds, never the same twice in a row, volume and pitch variation from a seeded RNG, `maxInstances`), `setListener`, and `render(span<float> stereo)`. Output is interleaved stereo float, clamped to -1..1 (clipped samples are counted).
- 3D: distance gain `1` up to `minDistance`, `(min/d) * (1 - (d-min)/(max-min))` to `maxDistance`, `0` beyond; constant-power pan on the listener's right vector (centre 1.0 on both ears, hard side sqrt 2 on one); 2D sounds play at unity. Voice limit: when full, the lowest priority (then quietest, then oldest) is stolen unless it outranks the newcomer, which is then refused. Gain, bus and position changes ramp linearly over the next block.
- Device: `AudioOutput::open(rate, fill, &error)` (platform, SDL3 audio stream, callback on the device thread). Tests never open a device; `SDL_AUDIODRIVER=dummy` runs the device path silently.
- Player: `--audio-demo SECONDS` (audio only, no window or GPU; plays on the default device, or with `--headless` renders offline) and `--audio-dump FILE.wav` (offline float WAV, byte-identical between runs). A hum orbits the listener on bus `music`, footstep events alternate left and right on `sfx`.
- Observability: log category `audio`, Tracy zones `AudioMixer::create/render`, stats `audio.sounds/buses/voices/voicesStarted/voicesFinished/voicesStolen/voicesRejected/eventsPosted/framesRendered/clippedSamples/renderMicros/peakPermille`.
- Tests: `Mixer: ...`, `Buses: ...`, `Spatial: ...`, `Voices: ...`, `Events: ...`, `Sound: ...` (21 cases in `tests/audio/audio_mixer_tests.cpp`: exact samples, resampling, loops, bus products and ramps, attenuation and pan numbers, stealing, event determinism) and ctest `audio_demo` (`tests/audio_demo.py`). Not done: Doppler, reverb, occlusion, HRTF, streaming, audio assets in the pipeline, ECS audio components, surface-driven footsteps.

## Navigation (`stok/nav/`, Task 7.10, decision 057)

- `NavMesh::build(NavGeometry | vertices+indices, NavMeshConfig, &error)` (module `nav`, `core` only; Recast and Detour are private): triangles counter-clockwise seen from the walkable side, metres, Y up. One mesh per agent size (`agentRadius/Height`, `maxClimb`, `maxSlopeDegrees`); the walkable area is already shrunk by the radius. Bad input (no triangles, index out of range, non-finite vertex, bad config, grid over 16 M cells, nothing walkable) returns null with a reason.
- Queries: `findPath(start, end, NavQuery{searchExtents})` gives `NavPath{status, points, length}` with `Found`, `Partial` (end unreachable; points lead to the closest reachable spot), `StartOffMesh`, `EndOffMesh`; `nearestPoint`; `raycast` (straight walk along the mesh, `blocked` + hit point). Not thread-safe.
- Observability: log category `nav`, Tracy zones `NavMesh::build/findPath/nearestPoint/raycast`, stats `nav.polygons/vertices/buildMicros/pathQueries/pathsFound/pathsPartial/pathsFailed/rayQueries/pointQueries` via `reportStats`.
- Tests: `Nav: ...` (13 cases in `tests/nav/nav_mesh_tests.cpp`: open floor, wall with gap, sealed room, chasm and bridge, step heights, stairs and ramps, ceilings, doorway width, off-mesh points, raycast, determinism, bad input, stats).

### Crowd (`stok/nav/nav_crowd.hpp`, Task 7.11, decision 058)

- `NavCrowd::create(mesh, config)`, `addAgent` / `removeAgent` (generation-checked `NavAgentId`), `setPosition` (the real position, every tick), `setTarget` (finds the path now, returns its `NavPathStatus`), `stop`, `update(dt)`, `desiredVelocity` (horizontal m/s for `PhysicsCharacterInput::velocity`), `state` (`Idle Moving Arrived Unreachable Stuck OffMesh`), `path`. The crowd steers only; the character controller moves the body.
- Observability: log category `nav`, Tracy zones `NavCrowd::create/update`, stats `navcrowd.agents/updates/agentSteps/repaths/arrivals/unreachable/stuck`.
- Tests: `Crowd: ...` (10 cases in `tests/nav/nav_crowd_tests.cpp`, a physics world and a navmesh from the same boxes: wall gap, unreachable cage, off mesh, two agents passing, a group at one point, retarget and repath, stuck, determinism, ids, stats).

## Game modules (`stok/game/game_module.hpp`, `stok/platform/dynamic_library.hpp`, Task 8.2, decision 061)

Game code lives in a DLL that exports `stokGetGameModule()` (`STOK_DEFINE_GAME_MODULE`), a table with API version, engine version, build config and the callbacks `registerTypes`, `registerSystems`, `onShutdown`. The project names it in `settings.gameModule` (`fps_game` -> `fps_game.dll` next to the executable). `GameModule::open` loads the library and refuses (log category `game`, `game.module.refused`, a message naming the file) a missing file, a library without the entry point, another API version or struct size, an incompatible engine version (0.x: major.minor equal) and a different build config (debug/release, +asan). The player opens it right after the project (types into the registry scene files are read with, systems into the World before the first tick); the editor does the same per opened project (`EditorScene::useGameModule`, systems run during Play). A refused module never stops the program. Systems are named `<module>.<name>` (`fps_game.clamp_health`). A library is never unloaded in 8.2 (the World holds code pointers into it); hot reload is Task 8.3 (below). Stats: `game.module.loaded/.components/.systems/.opened/.refused`. Tests: `GameModule: ...` (5 doctests, validation and the real fps_game module), `game_module_smoke` (player end to end: a scene with over-max health is clamped by the module's system; missing module and non-module library are refused), `editor_smoke` (the editor loads the module).

### Module hot reload (`GameModuleHost`, Task 8.3, decision 062)

The player (`game.hot_reload=true`, read at startup) loads the module from a private copy under `<project>/.cache/modules/load_N/` and polls the original once per 250 ms; a changed file that is stable over two polls is reloaded between frames: open and validate the new copy, save the module's component values through reflection, remove the old systems, component pools and reflection entries, unload, register the new module, write the values back (dropped fields are logged, new fields keep defaults). A failure at any step keeps the old module or puts it back. Without the cvar a changed file is ignored and a restart picks it up. Modules unsubscribe their event-bus handlers in `onShutdown` and keep no engine pointers across frames. The editor loads its module once. Stats `game.module.reloads/.reload_failures/.last_reload_us`. Tests: 4 `GameModuleHost: ...` doctests (two prebuilt builds swapped mid-run, a failed reload, change detection), `game_module_reload_smoke` (a real player, the file overwritten while it runs; a broken file; hot reload off).

## The editor (`editor/`, Tasks 6.1 to 6.8, decisions 040, 041 and 042)

`stok_editor` is a client of the engine library like the player (public headers only). Log category `editor`, Tracy zones `editor frame`, `editor shell`, `project browser`, `create project`, `editor camera`, `editor scene load`, `editor scene update`, `hierarchy panel`, `hierarchy rows`, `inspector panel`, `inspector set field`.

- **Run:** `stok_editor [--project PATH] [--headless] [--frames N] [--width N --height N] [--screenshot PNG] [--stats JSON] [--user-dir DIR] [--reset-layout] [--input-script JSON] [--dir PATH]`. Without `--project` the project browser is shown; with one (a `.stokproj` or its folder) the workspace. `--headless` uses SDL's dummy driver and renders offscreen (the GPU is always used). The renderer target has the size of the window and follows it when a swapchain exists. `--input-script` plays scripted input instead of the real devices (the same format as the player's), which is how the tests drive the camera.
- **Windowless jobs:** `--list-templates` (tab separated id, name, description) and `--new-project NAME [--template ID] [--dir PATH] [--templates-dir PATH]` (prints the path of the new `.stokproj` as its last line). Exit codes as the player's: 0 ok, 1 runtime failure (disk), 2 bad command line or name or existing target folder, 3 project, template or input file missing or invalid.
- **Shell (`editor_shell.*`):** `EditorShell::draw()` runs inside `RenderView::ui`: main menu (File: Close Project, Exit; View: panel toggles, Reset Layout; Help: About), a dockspace over the whole target, the status bar (project name, engine version) and five panels (Hierarchy, Viewport, Inspector, Assets, Console); Assets and Console are empty frames until Tasks 6.6 and 6.8. The default layout is built with `DockBuilder` (hierarchy left 18%, inspector right 26%, assets and console as tabs below 28%, the viewport in the middle). The layout is ImGui's ini text in `user://editor_layout.ini` (written when ImGui marks it dirty and always at exit, but only after the workspace was drawn; a file without a dockspace node counts as no layout).
- **Project browser (`project_browser.*`):** recent projects (`user://recent_projects.txt`), a path to open, and name, location and template for a new project (default location `%USERPROFILE%\Documents\Stokbrot Projects`, or `--dir`). `draw()` returns the click as a `BrowserAction`; `main` does it (open: `Project::load`, mount `project://`, window title, recent list; create: `createProjectFromTemplate`, then open) and reports errors back as a message on the screen.
- **Templates (`project_templates.*`, `templates/`):** see decision 041. `templates/empty` makes a project with a `Main Camera` and a `Sun` in `scenes/main.scene` (the file is in the canonical saved format: the test makes the player load and re-save it byte for byte).
- **Viewport (`editor_scene.*`, `editor_camera.*`, decision 042):** `EditorScene` is the open project's world, `TypeRegistry`, `AssetManager` and `SceneRuntime` (the same wiring as the player), created when a project opens and destroyed before the renderer; it loads `startScene` and builds the render list every frame. `main` replaces the list's camera with the editor camera's matrices fitted into the Viewport panel's rectangle (`cameraViewProjectionInRect`), uses the scene's lights (a default sun when it has none), a procedural sky whose sun follows the first directional light, the post chain and a fixed +1.5 EV. A scene without meshes draws only the clear colour (the lit path needs a draw).
- **Hierarchy and inspector (`scene_editing.*`, `scene_panels.*`, Task 6.3):** `SceneEditing` is the one place that changes the open scene: selection, `setField` / `addComponent` / `removeComponent` by component and field name through the reflection registry (type, range, enum index and read-only are checked there; a refused edit changes nothing and returns the reason), `createEntity` (Name, Id, Transform), `destroyEntity` (with children), `reparent` (refuses a cycle), and `rows()` (the tree depth first, roots in creation order). It has no GPU or window, so tests drive it directly; Task 6.4 keeps the undo history in here. `ScenePanels` draws the panels inside the shell's windows (`EditorShell::setPanelContent`): the Hierarchy lists rows, selects on click, creates (`+ Entity`, context menu `Create Child`), deletes (button, context menu, Delete key) and reparents by drag and drop (dropping on the empty space makes a root); the Inspector shows every component of the selected entity with a widget per field type (checkbox, drag number with the field's range and step, vec3, colour, rotation as Euler degrees, text, GUID text applied with Enter, enum combo, entity name), read-only fields disabled, hidden ones left out, tooltips, `Add Component` and a context menu `Remove Component` (the Id cannot be added or removed). Components registered by a game appear without editor code. Not done: multi-selection, renaming in the hierarchy, asset pickers for GUID fields (6.6), copy and paste.
- **Undo and redo (Task 6.4, in `SceneEditing`):** every accepted change is one history entry (at most 256). A `setField` entry stores the entity GUID, component, field and the old and new value; the edits of one drag on the same field merge into one entry until `endGesture()` (the panels call it when the widget is released). Everything structural (create, destroy, reparent, add or remove component, an entity-reference field) stores the whole scene text (`saveSceneToString`) before and after; undo destroys the world's entities and loads that text, so the scene is the same bytes as before and sibling order is kept. Entities come back with their GUIDs but new handles; the selection is restored by GUID. A new change after an undo drops the redo stack. The Edit menu (`ScenePanels::drawEditMenu`, added with `EditorShell::setEditMenu`) has Undo and Redo; Ctrl+Z, Ctrl+Y and Ctrl+Shift+Z work from every panel except while text is typed. Stats: `editor.undo.steps`, `.undone`, `.redone`.
- **Gizmos and picking (`gizmo.*`, `viewport_tools.*`, Task 6.5, decision 043):** `Gizmo` is the maths without ImGui: handle polylines (a line per axis for Move and Scale, a ring for Rotate, a constant ~110 px long), which axis the pointer is over (within 7 px), and what a drag does (Move: the closest point of the pointer's ray to the axis; Scale: the ratio of those distances on the entity's own axis; Rotate: the angle around the ring's plane). `ViewportTools` runs inside the Viewport panel: the Move / Rotate / Scale buttons and W / E / R, the handles drawn with ImGui's draw list, drags applied through `SceneEditing::setField` on Transform (converted into the parent's space; a drag is one undo step, `endGesture` on release), and the click that asks for a pick. Picking: `MeshDraw::pickId` (the runtime sets `pickIdOf(entity)`), `DebugView::EntityId` (`entity_id`; flat unlit colour, decoded so the sRGB target holds the id's bytes) and `RenderView::offscreen` (no swapchain, no UI). `main.cpp` serves a click at the start of the next frame with one extra offscreen frame and `entityFromPickId`; a click on the sky clears the selection. Stats `editor.gizmo.drags`, `editor.pick.requests`, `.hits`, `editor.selection`.
- **Asset browser (`asset_browser.*`, `asset_filter.*`, Task 6.6):** the Assets panel scans `project://assets` with `AssetDatabase` (read only, `fix` off; a note says when files have no `.meta`) at start and on Refresh, and shows a grid of tiles with a name filter (case-insensitive, file name only), a type filter and a size slider. A texture's tile is the texture: `AssetManager::loadTexture` from the cooked file, only for tiles that are on screen and at most 64 at a time, drawn with `Renderer::uiTextureId` (the UI shader encodes an sRGB texture again, bit 32 of the id); models and materials get a coloured tile with the type's name (no rendered model previews). A tile can be dragged (payload `stok.asset`, a Guid): dropping it on a GUID field of the inspector assigns the asset. Context menu: Copy GUID, and for a model Add to Scene (a new entity with a MeshRenderer). The editor now mounts `cache://` at the project's `.cache` (where `stok_cooker` and the player look), and the user folder's cache when no project is open. Stats `editor.assets.listed`, `.shown`, `.thumbnails`, `.refreshes`, `.added_to_scene`.
- **Play-in-editor (`EditorScene::play/pause/stop`, Task 6.7):** the viewport toolbar has Play / Pause (Resume) / Stop. Play stores `saveSceneToString` and the selection, switches `SceneEditing` to not recording (edits and gizmo drags still work on the live world but make no undo entries; Undo/Redo do nothing) and runs the simulation in the editor world with a `FrameClock` (`world.runFixedTick` per tick, `runFrame` with the clock's alpha), as the player does. Stop restores the stored text through the same destroy-roots + load path as undo, so the scene text equals the one before Play and the old undo history is valid again. Stats `editor.play.state` (0/1/2), `.starts`, `.stops`, `.ticks`, `.stop_identical` (1 when the text after Stop equals the stored one).
- **Console, stats and project settings (`console_panel.*`, `console_filter.*`, `project_settings.*`, Task 6.8):** the Console panel has three tabs. *Log* shows the lines from `stok::logHistory` (a 4000-line ring in the log module, read with a serial so the panel only fetches new lines; polled every frame, also while hidden) with a minimum level, a category combo, a text filter, Clear and auto-scroll; the time of a line is in its tooltip, not in the text. *CVars* lists `CVarRegistry::list()` with a filter and edits values in place (checkbox, integer, float, text; Enter applies) on the Runtime layer, so validators and read-only flags of the registry apply and a refusal is shown next to the filter. *Stats* shows the last, average and worst frame time of the last 120 frames with a graph and every counter of `FrameStats::counters()` (the stats source is the same publish calls as the exit stats file, run only while the tab is visible). File > Project Settings... opens a window on a copy of the project's start scene and `settings` table (bool/int/number/string, add and remove); Save calls `Project::setStartScene/setSetting/removeSetting/save`, which rewrites only `startScene` and `settings` of the `.stokproj` and keeps every other field. Stats `editor.console.log_lines/.log_shown/.cvar_edits/.cvar_refused/.stat_counters`, `editor.settings.saves/.save_failures`.
- **Editor camera (`EditorCamera`):** an orbit camera that also flies; it starts at the scene's active camera. Right button held over the viewport: look, W/A/S/D move, E/Q up/down, Shift x4, wheel changes the speed. Middle button: pan. Alt + left button: orbit around the pivot. Wheel: zoom towards the pivot. Drags start only over the viewport, continue until the button is released, and the pointer is captured (relative mouse mode) during one; keys do nothing outside a fly drag. cvars `editor.camera.fly_speed` (4 m/s) and `editor.camera.look_sensitivity` (0.003 rad/count). The editor camera is not a scene entity and is not saved.
- **Stats:** `editor.edits`, `editor.edits.refused`, `editor.entities.created/.destroyed/.reparented`, `editor.components.added/.removed`, `editor.inspector.widgets`, `editor.camera.moved_frames/.position_mm.x/.y/.z/.yaw_mrad/.pitch_mrad/.distance_mm`, the world's `scene.*`, the asset manager's `asset.*` and `runtime.*`, `input.events` (with a script), `editor.frames` (workspace frames), `editor.panels.visible`, `editor.layout.built/.loaded/.saved`, `editor.menu.exit_requests`, `editor.browser.frames/.templates/.recent`, `editor.projects.opened/.created/.closed/.open_failures`, `editor.skipped_frames`, plus the renderer's and the GPU's.
- **Input:** `Window::pollEvents(&input)` feeds `InputState`; the editor's window is created with `textInput` so typed characters arrive in `InputState::textInput()`. Not done: DPI scaling, shortcuts, fonts and icons, native file dialogs (all later or by hand).

## Performance harness (Task 10.0, decision 079)

`stok::PerfRecorder` (core) is a ring buffer of the newest frames: CPU ms, GPU ms per pass (`GpuDevice::passTimes()`, up to 2 frames old), draws and triangles (`Renderer::drawCallsTotal()` / `trianglesDrawnTotal()` deltas). `publishStats` writes `perf.frames/.draws/.triangles` and `perf.cpu`, `perf.gpu`, `perf.pass.<name>` with `.p50Us .p95Us .p99Us .maxUs .avgUs`. `stok/render/perf_overlay.hpp` draws the graph and pass table with ImGui for the player (`perf.overlay`, `perf.overlay_freeze` = fixed numbers for the golden) and for the editor's Performance panel (`editor/src/perf_panel.*`, closed by default, `--perf-panel` opens it; it also spawns `stok_player --headless --benchmark` in the background and compares with `user://perf/baseline_NAME.json`). `stok_player --benchmark NAME [--bench-out FILE]` loads `engine_assets/bench/NAME.json` (`BenchmarkSpec`: scene, input_script, frames, warmup, fixed_dt, cvars) and writes `bench_NAME.json`. Tools: `tools/perf_run.py` (median of N runs), `tools/perf_compare.py` (table, regression exit code). Baselines: `tests/perf/baseline_3060ti/`. Stats: `editor.perf.frames/.draws/.benchmarks_*`.

## The player (observability harness)

`stok_player [options]`: opens a window (or, with `--headless`, a window on SDL's dummy driver) and runs the main loop described above.
Every automated run passes `--headless`; a plain run opens a real window that stays until it is closed or Ctrl+C.

| Flag | Meaning |
|---|---|
| `--headless` | no display: SDL's dummy video driver |
| `--headless-vulkan` | `--headless`, and create the Vulkan device and the renderer (no swapchain) for the run, destroyed before the stats are written; `--screenshot` does the same; non-headless runs also create the device, renderer and swapchain and present (Task 2.5) |
| `--frames N` | run exactly N rendered frames, then exit; without it, run until the window closes or Ctrl+C |
| `--relative-mouse` | hide and capture the pointer, raw unaccelerated motion; a hand-check tool (docs/HUMAN_CHECKS.md), recorded as `run.relativeMouse` |
| `--audio-demo SECONDS`, `--audio-dump PATH` | audio only (Task 7.9), see "Audio" above |
| `--fixed-dt SECONDS` | advance the clock by a constant frame time instead of real time (deterministic, no sleeping; 0 < dt <= 10) |
| `--stats PATH` | write the stats JSON (below) |
| `--project PATH` | open a project: a `.stokproj` file or a folder with exactly one |
| `--save-scene PATH` | write the world to this `.scene` file when the run ends with exit code 0 (Task 4.5b; the camera entity the player made itself is left out) |
| `--scene PATH` | load this `.scene` file (Task 4.5a) into the world; without it the project's `startScene` is loaded when the file exists and no `render.debug_model` / `render.debug_texture` / `render.test_scene` / `render.test_cube` is set; a broken scene exits with code 1 and names file, entity, component and field |
| `--input-script PATH` | play a scripted input file (events at given rendered frames) instead of the real devices; format in `stok/platform/input_script.hpp`; an invalid file exits with code 3 and names the offending event |
| `--input-trace PATH` | write the input state of every rendered frame as JSON (what a test compares against) |
| `--seed N` | recorded in the stats (nothing random exists yet) |
| `--screenshot PATH` | save the last rendered frame as PNG (a real or `user://` path; implies the Vulkan device and renderer; exit 1 if no frame was rendered or the file cannot be written). Size and colour: `--set render.width=64 --set render.height=48 --set "render.clear_color=0.5 0.25 0 1"` |
| `--log PATH` | also write the log to this file (exit code 1 if it cannot be created) |
| `--log-level LEVEL` | same as `--set log.level=LEVEL` |
| `--set NAME=VALUE` | set a cvar for this run (Runtime layer); repeatable; a wrong name, type or value exits with code 2 |
| `--user-dir PATH` | the real folder behind `user://` (default `%APPDATA%\Stokbrot\<project name, or "player">`, unsafe characters in the name become `_`) |
| `--save-config` | after a successful run, write the changed saved cvars to `user://user.cfg` |
| `-h`, `--help` | usage |

**Exit codes** (`player/src/exit_codes.hpp`): `0` ok, `1` runtime failure (for example the stats file cannot be
written), `2` usage error, `3` input file missing or invalid (project, input script), `4` not available yet (no flag uses it at the moment).
After argument parsing, every exit writes the stats file (if requested) with `run.exitCode` filled in.

**Stats JSON, `schemaVersion` 1** (`engine/include/stok/core/frame_stats.hpp`):

```json
{ "schemaVersion": 1, "engineVersion": "0.2.0",
  "run": { "headless": true, "seed": 0, "framesRequested": 10, "project": "Sandbox", "exitCode": 0 },
  "frames": 10, "totalTimeMs": 0.0003,
  "frameTimeMs": { "min": 0.0, "avg": 0.00003, "max": 0.0001, "p95": 0.0001 },
  "counters": { "inputEvents": 3, "log.warnings": 0, "log.errors": 0, "log.critical": 0 } }
```

`p95` is the nearest-rank 95th percentile. `run` holds only what was set for that run, including one `cvar.<name>` entry
for every cvar whose value differs from its default (for example `"cvar.log.level": "debug"`).

## Project model

A project is a folder with one `<name>.stokproj` JSON file (`name`, `engineVersion`, `startScene`, optional flat
`settings`). `stok::Project::load()` accepts the file or the folder, reports errors as values that name the file, and
applies the version rule of decision 006. `Project::resolve()` maps project-relative paths to absolute ones and rejects
absolute paths and `../` escapes. It does not follow symlinks; new code should use `project://` paths through the VFS
instead (it is stricter and link-safe), and `resolve()` is kept for the project loader's own checks.
The scene named by `startScene` does not have to exist yet.

### Reflection for data (Task 8.4, decision 063)

`registerStruct<T>(registry, name)` (`stok/scene/data_reflection.hpp`) registers a plain struct with scalar fields, nested structs (`nested`), lists of scalars (`list`) and lists of structs (`structList`); nested types are registered first. `readData<T>` / `writeData<T>` (and the untyped `dataFromJson` / `dataToJson`) convert to and from JSON: keys in registration order, unknown keys are errors, missing keys keep their value, a list replaces the list, a failed read changes nothing. Errors have the form `file: waves[2].count: reason`. `TypeRegistry::removeStruct` and `GameModule::teardown` unregister structs for module reload. Stats `scene.reflection.structs`, `data.reads/.read_failures/.writes`. Tests: 7 `DataReflection: ...` doctests.

### Data files (`DataStore`, Task 8.5, decision 064)

Every `*.json` in `project://data/` is a data object: `"$type"` names a struct registered with `registerStruct`, the file name is the object's name. `DataStore::get<T>(name)` (from a system: `stok::dataStore(world)`) returns it. The player (projects with a game module) scans at startup and, with `data.hot_reload` (default true), polls every `data.poll_ms` (250): a changed file is read completely into a fresh object and replaces the running data in place only if every check passed; a broken file keeps the last good data, is logged once and listed in `errors()` ("project://data/tuning.json: speed: expects a number"). It does not use module hot reload; around a module reload the player calls `suspend()` / `resume()` because data objects of module structs must not outlive the module. Stats `data.files/.loaded/.reloads/.reload_failures/.errors`. Tests: 8 `DataStore: ...` doctests, `data_reload_smoke` (a real player, the file edited while it runs, a broken file, broken at startup, `data.hot_reload=false`).

### Gameplay façade (Task 8.6, decision 065)

`stok/game/gameplay.hpp`: free functions in `stok::game` over plain-integer handles (`EntityId`, `TimerId`, `HandlerId`), the only engine surface the game project uses besides reflection, the module API and `World`: `spawn/destroy/alive/find/name`, `position/setPosition/rotation/setRotation`, `raycast`, `playSound`, `onEvent/offEvent/emit` (string-named events with an entity subject, also published as `GameEvent` on the world's bus), `after/every/cancel/time` (simulation time, advanced by the `gameplay_timers` PreSimulation system, so `--fixed-dt` runs are deterministic) and `data<T>(world, name)` (the DataStore). The services live in a `Gameplay` object the player attaches to the world; physics and audio are plugged in through `setRaycastBackend` / `setSoundBackend` (the game module cannot include them, and `game` depends on core/platform/scene only). The player does not connect those two yet (it has no physics world or mixer): raycasts find nothing and sounds are only logged (stats run value `game.sound_log`, "name@time,..."). Callbacks are module code: before a module reload the player calls `Gameplay::clearCallbacks()`, and a module registers its handlers when `callbacksStale(world, seen)` is true (first tick, after each reload). fps_game's door/trigger/alarm (`projects/fps_game/code/src/level.cpp`, components `Door`, `Trigger`, `Mover`, data `alarm.json`) use only the façade. `tools/check_deps.py` limits `projects/fps_game` to core, the façade, the module API and the reflection/world headers. Stats `game.timers/.handlers/.timers_fired/.events_emitted/.sounds/.raycasts`; log category `game`. Tests: 9 `Gameplay: ...` doctests (one with a real `PhysicsWorld` behind the raycast hook), `door_alarm_scenario` (real player, `--fixed-dt`, shipped and replaced `alarm.json`).
