Each task should take one agent session. If a task fails twice, split it instead of retrying.

Phases 0 to 11 are done. Full task text and reports: [docs/archive/TASKS_done.md](archive/TASKS_done.md).

## Index of finished tasks

### Phase 0: Project setup and observability
- 0.1 Environment check: done
- 0.2 Repository skeleton and presets: done
- 0.3 Shader build step: done
- 0.4 Architecture guardrails: done
- 0.5 Agent observability harness: done
- 0.6 Project file and `Project` class: done
- 0.7 Conventions and decision-record docs: done

### Phase 1: Core and platform
- 1.1 Logging, asserts, crash helpers: done
- 1.2 CVars and config files: done
- 1.3 Virtual file system: done
- 1.4 Memory tools: done
- 1.5 Handle pool template: done
- 1.6 Job system (dec 007): done
- 1.7 SDL3 platform layer and main loop: done
- 1.8 Input device layer: done
- 1.9 Tracy integration: done

### Phase 2: Vulkan bring-up and first renderer
- 2.1 Instance, device, validation (dec 013): done
- 2.2 VMA and resource module (dec 014): done
- 2.3 Frame system and deletion queue (dec 015): done
- 2.4 Offscreen render and screenshot readback (dec 016): done
- 2.5 Swapchain and presentation (dec 017): done
- 2.6 Pipeline builder and shader loading (dec 018): done
- 2.7 Buffers, upload path, vertex pulling (dec 019): done
- 2.8 Depth, reversed-Z, camera (dec 020): done
- 2.9 Textures, mipmaps, samplers (dec 021): done
- 2.10 Bindless descriptor array (dec 021): done
- 2.11 HDR target and blit (dec 021): done
- 2.12a Debug names, labels, GPU timestamps (dec 021): done
- 2.12b ImGui overlay with theme (dec 022): done
- 2.13 Clean shutdown: done

### Phase 3: Assets and the cooker
- 3.1 GUIDs, `.meta` files, asset database (dec 023): done
- 3.2 Cooked `.stok` format (dec 023): done
- 3.3a Mesh importer (cooker): done
- 3.3b Renderer draws cooked meshes: done
- 3.4a BC formats on the GPU: done
- 3.4b Texture importer (cooker): done
- 3.5 Materials and glTF material conversion (dec 024): done
- 3.6a Runtime asset manager (synchronous): done
- 3.6b Async loading (dec 025): done
- 3.7 Hot reload: done
- 3.8 Load the Sponza test scene: done
- 3.9 Fly camera in the player: done

### Phase 4: Scene, entities, reflection
- 4.1 World, EnTT, stage schedule: done
- 4.2 Transform and hierarchy: done
- 4.3a Render list: done
- 4.3b `runtime` module and extraction: done
- 4.4 Reflection registry: done
- 4.5a Scene serialization (JSON) (dec 028): done
- 4.5b Prefabs and the "done when" run: done
- 4.6 Event bus: done
- 4.7 Game-defined component test: done

### Phase 5: Lighting, materials, render graph
- 5.1 Material buffer and per-draw data (dec 030): done
- 5.2 Light buffer and PBR shading (dec 031): done
- 5.3 Depth pre-pass (dec 032): done
- 5.4a GPU-layer prerequisites (dec 033): done
- 5.4b Render graph v1 (two sessions) (dec 029): done
- 5.5 Cascaded shadow maps (dec 034): done
- 5.6 Spot and point shadows in an atlas (dec 035): done
- 5.7 Sky and IBL precompute (compute) (dec 036): done
- 5.8 Post chain: exposure, bloom, tonemapping (dec 037): done
- 5.9 Visibility flags and view-model pass (dec 038): done
- 5.10 Debug views (dec 039): done

### Phase 6: Editor
- 6.1 Editor shell, docking, theme, project browser, templates (dec 040, 041): done
- 6.2 Viewport with offscreen rendering and editor camera (dec 042): done
- 6.3 Hierarchy and inspector from reflection: done
- 6.4 Undo/redo command system: done
- 6.5 Gizmos and picking (ID buffer) (dec 043): done
- 6.6 Asset browser with thumbnails: done
- 6.7 Play-in-editor (dec 044): done
- 6.8 Console, stats panel, project settings (dec 045): done

### Phase 7: Gameplay foundations
- 7.1 Input actions and contexts (dec 046): done
- 7.2 Debug drawing (dec 047): done
- 7.3 Jolt integration: world, bodies, layers (dec 048): done
- 7.4 Scene queries and surface types (dec 049): done
- 7.5 Triggers and collision events (dec 050): done
- 7.6 Character controller (CharacterVirtual) (dec 051): done
- 7.7 Camera rig: first-person, third-person, switching (dec 052): done
- 7.8 Animation: done
- 7.9 Audio: buses, 3D sounds, sound events, voice limits (dec 056): done
- 7.10 Navigation: Recast/Detour build and queries (dec 057): done
- 7.11 Crowd/agents following the character controller (dec 058): done

### Phase 8: Lua and game modules
- 8.1 Engine as shared library (dec 060): done
- 8.2 Game module interface and loader; fps_game module (dec 061): done
- 8.3 Module hot reload (dec 062): done
- 8.4 Reflection for data (dec 063): done
- 8.5 Data-driven content with a watcher (dec 064): done
- 8.6 Gameplay façade (dec 065): done

### Phase 9: Vertical slice
- 9.0 Plan docs and CC0 assets (dec 066): done
- 9.1 Physics in the world (dec 067): done
- 9.2 Input actions, player character, camera rig (dec 068): done
- 9.3 Audio in the player (dec 069): done
- 9.4 Animation in the world (dec 070): done
- 9.5 RmlUi integration and HUD (dec 071): done
- 9.6 Settings and menus (dec 072): done
- 9.7 Save/load via reflection (dec 073): done
- 9.8 Weapon (dec 074): done
- 9.9 Enemy AI (dec 075): done
- 9.10 Level, scripted events, objective (dec 076): done
- 9.11 First export (folder): done

### Phase 10: Performance
- 10.0 Perf harness and tooling (decision 079): done
- 10.1 Pixel-shader cost (decision 080): done
- 10.2 Mega-buffers and GPU scene (decision 081): done
- 10.3a CPU frustum culling (dec 082): done
- 10.3 Frustum culling, GPU culling, indirect draws (dec 082, 083): done
- 10.4 Hi-Z occlusion culling (decision 084): done
- 10.5 LOD selection (decision 085): done
- 10.6 Meshlets (dec 086): done, opt-in
- 10.7 Parallel command recording and render-thread option (dec 087): closed without code
- 10.8 Async transfer and streaming (dec 088): closed without code
- 10.9 Pipeline pre-creation and cache warm-up (dec 089): done
- 10.10 Frame limiter and latency options partly (dec 090): done

### Phase 11: Advanced visuals
- 11.0 Plan and quality presets (dec 091): done
- 11.1 Motion vectors and jitter (dec 092): done
- 11.2 TAA (dec 093): done
- 11.3 Render scale and FSR 1 (dec 094): done
- 11.4 Clustered lights (dec 095): done
- 11.5 Decals (dec 096): done
- 11.6 GPU particles (dec 097): done
- 11.7 GTAO (dec 098): done
- 11.8a Reflection probes (dec 100): done
- 11.8b SSR (dec 102): done
- 11.9a Lightmap UVs (dec 103): done
- 11.9b Lightmap baker (dec 104): done
- 11.9c Lightmaps at runtime (dec 105): done
- 11.10 Volumetric fog (dec 106): done
- 11.11 Phase end: done

## Phase 12: Shipping (decision 110)

Order: 12.0, 12.3, 12.1a, 12.1b, 12.2, 12.4, 12.5. Every task: decision note, ARCHITECTURE section, log category + stats + Tracy zone
(rule 9), `check_deps`, the task's tests, full `ctest --preset dev -L fast` before the commit.

```
TASK 12.0: Phase 12 plan
Goal: user decisions and task list written down. Deliverables: decision 110, this section, editor round 1 comments renamed.
Acceptance: link check of docs/ passes. Human check: no.

TASK 12.3: Crash reports and first-launch checks
Read first: engine/src/core/crash.cpp, stok/core/log.hpp, player/src/main.cpp (startup, user mount), CMakePresets.json (release flags).
Goal: every crash (SEH, uncaught C++ exception, abort, invalid parameter, pure call) leaves a minidump and the last log lines in
  user://crashes and tells the user where; a missing Vulkan 1.3 GPU or an unwritable user dir gives a readable message, not a silent exit.
Deliverables: installCrashHandler(CrashConfig) (dbghelp MiniDumpWriteDump, std::set_terminate, SIGABRT, _set_invalid_parameter_handler,
  _set_purecall_handler, re-entrancy guard, chains to the previous filter), log ring buffer for the last ~200 lines, message box unless
  headless, player and editor wired, release preset keeps PDBs, hidden `--crash-test access|abort|exception`, env STOK_TEST_FAIL_GPU=1,
  tools/symbolize_dump.py (cdb from the Windows Kits), tests/crash_scenario.py.
Constraints: no upload; never write outside --user-dir in tests; no new vcpkg dependency.
Acceptance:
  1. ctest --preset dev -R crash_scenario -> each crash kind leaves a .dmp and a .log, exit code non-zero; with cdb installed the stack
     names the stok:: crash-test function (else that check SKIPs).
  2. STOK_TEST_FAIL_GPU=1 stok_player --headless -> exit code 4 and the message on stderr.
Out of scope: crash upload, symbol server. Human check: yes (how the message box reads).

TASK 12.1a: Pak format, writer and VFS archive mount
Read first: stok/core/vfs.hpp, engine/src/core/vfs.cpp, cooker/src/export.cpp (folder list), decision 077.
Goal: a read-only .stokpak that the VFS mounts beside folders.
Deliverables: stok/core/pak.hpp (format STOKPAK\0 v1: header, entries `scheme/relative` + offset + size + xxh64, uncompressed, 16-byte
  aligned), PakWriter, PakReader, Vfs::mountArchive (exists/readFile/readText/listDirectory; resolveToDisk says "inside an archive";
  loose folders win at equal scheme), stats vfs.archive.*, `stok_cooker pack --project P --out F.stokpak`.
Acceptance:
  1. ctest --preset dev -R "^Pak:" -> round trip, folder-over-pak priority, truncated/corrupt index refused, bad hash detected, path
     validation, merged listing.
  2. stok_cooker pack --project projects/fps_game --out <tmp>/fps_game.stokpak -> exit 0.
Out of scope: compression, encryption, streaming. Human check: no.

TASK 12.1b: Runtime reads only through the VFS
Read first: player/src/main.cpp (loadSceneFile, start scene), engine/src/runtime/scene_lightmaps.cpp, engine/src/game/data_store.cpp,
  engine/src/asset/asset_watcher.cpp, engine/src/runtime/ui_runtime.cpp (disk scan).
Goal: a game whose runtime folders exist only inside a pak runs unchanged.
Deliverables: start scene through vfs.readText + loadSceneFromString (a real --scene path still works), SceneLightmaps reads through the
  VFS, DataStore loads pak files once (no hot reload from a pak), watchers switch off without a disk folder, the player mounts
  `*.stokpak` in the project root and engine.stokpak next to the exe.
Acceptance:
  1. ctest --preset dev -R pak_scenario -> fps_game packed, scenes/ ui/ data/ config/ sounds/ anim/ .cache/cooked deleted, the
     level_scenario input script passes the same checks, vfs.archive.reads > 0, zero validation errors.
Human check: no.

TASK 12.2: Export with pak, zip, read-only folder and editor button
Read first: cooker/src/export.cpp, decision 077, editor/src/player_process.cpp, tests/export_scenario.py.
Goal: one command (or one editor click) gives a zip a player unpacks anywhere and runs.
Deliverables: export writes game/<name>.stokproj + game/<name>.stokpak; `--zip` via tar.exe -a; the module loads in place when
  game.hot_reload is off; cache:// writes go to the user dir when the game folder is read-only; MSVC runtime DLLs copied app-local;
  editor File > Export... runs the cooker as a child process, output in the Console, stats editor.export.*.
Acceptance:
  1. ctest --preset dev -R export_scenario -> no loose scenes or cooked files in the export, the read-only folder runs the level
     script, the zip lists the same files.
  2. ctest --preset dev -R editor_smoke -> the Export click produces the folder.
Human check: yes (unzip and play on a clean Windows PC; Windows Sandbox has no Vulkan GPU).

TASK 12.4: Engine SDK
Read first: CMakeLists.txt, engine/CMakeLists.txt, cmake/StokTargetDefaults.cmake, projects/fps_game/code/CMakeLists.txt, templates/empty.
Goal: a project outside the repo builds a game module with find_package(Stokbrot).
Deliverables: install() rules (stok headers, stok_engine.lib/.dll, glm and EnTT headers, exes + runtime DLLs + engine_assets,
  templates), StokbrotConfig.cmake + version file (stok::engine, stok_add_game_module()), templates/empty/code skeleton, docs/SDK.md.
Acceptance:
  1. ctest --preset dev -L slow -R sdk_scenario -> install from build/release to a temp prefix, a template project outside the repo
     configures, builds and runs headless with game.module.loaded == 1.
Human check: yes (follow docs/SDK.md in a fresh folder).

TASK 12.5: Phase end
Goal: docs and gates current. Deliverables: ARCHITECTURE (pak, export, crashes, SDK), CONVENTIONS (.stokpak done), HUMAN_CHECKS
  section 12, CLAUDE.md status. Acceptance: full ctest per preset (dev, debug, release) in the background, all green.
Status: Phase 12 done (12.0 to 12.4 committed one by one, 12.5 docs).
```

---

## Part 4: Prompts that work well with agents

- **Start of every task:** "Read AGENTS.md and docs/CONVENTIONS.md. Then read: <files>. Restate the goal and acceptance criteria in your own words before coding."
- **When stuck on a visual bug:** "Do not guess. Produce a screenshot of the failing case, a RenderDoc capture or readback of the intermediate image, and the validation output. Describe what you see, then form one hypothesis and test it."
- **Before finishing:** "List every acceptance command, run each, and paste the real output. List anything you could not verify and why."
- **If a task grows:** "Stop. Propose how to split this task into two or three smaller ones. Do not continue until I approve."
- **Review pass at phase end:** "Audit the repository against the dependency rules and the public API. List violations, unused abstractions, duplicated helpers, and TODOs. Do not fix; report."

## What you must keep for yourself

Choosing the game's feel, judging looks, hardware testing, performance profiling sessions, the architecture review at each phase gate, and deciding scope. An agent can write most of the code; it can't tell you whether the game is fun or whether the frame is pretty.