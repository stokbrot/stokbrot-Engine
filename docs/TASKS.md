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