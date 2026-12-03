Each task should take one agent session. If a task fails twice, split it instead of retrying.

Phases 0 to 12 and the usability round H are done. Full task text and reports: [docs/archive/TASKS_done.md](archive/TASKS_done.md).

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
- 12.0 Phase 12 plan (dec 110): done
- 12.3 Crash reports and first-launch checks: done
- 12.1a Pak format, writer and VFS archive mount: done
- 12.1b Runtime reads only through the VFS: done
- 12.2 Export with pak, zip, read-only folder and editor button: done
- 12.4 Engine SDK: done
- 12.5 Phase end: done

### Usability round H (after Phase 12, no phase number)
- H1 One project kind, code always there (dec 119): done
- H2 Premade entities, no Entity menu, no auto-rename: done
- H3 UI documents from the Assets panel, built-in default font (dec 120): done
- H4 Switching levels (dec 121): done
- H5 One-command SDK (dec 122): done
- H6 Menu/player/levels tutorial on the click flow: done

## Phase 13: Engine features (decision 123)

Goal: close the gaps every game made with the engine hits, whatever its genre. Features that only some games need are listed under
"Later" and are built when a game asks for them. Order: 13.1, 13.2a, 13.2b, 13.3d, 13.3a, 13.3b, 13.3c, 13.4, 13.5, 13.6, 13.7, 13.8, 13.9, 13.10.
Every task: decision note (124 on), ARCHITECTURE section, log category + stats + Tracy zone (rule 9), façade functions in
`stok/game/gameplay.hpp` where game code needs them, `check_deps`, the task's tests, full `ctest --preset dev -L fast` before the commit,
zero validation errors. Visual tasks: a cvar that switches the effect off gives an image identical to the current goldens.

Later (game dependent, built when a game needs them): terrain + sculpting, foliage, water, vehicles, AI perception, behaviour trees,
morph targets / facial animation, sequencer / cutscenes, editor plugins, multiplayer networking (a phase of its own).
Not planned (reasons in decision 123): deferred rendering, virtualized geometry/textures, 2D sprites and tilemaps, cloth, destruction,
HRTF, platform services, asset store, analytics, version control inside the editor.

```
TASK 13.1: Physics and audio in the player's façade
Read first: CLAUDE.md (known gap), engine/include/stok/game/gameplay.hpp (backend hooks), engine/src/runtime/gameplay_glue.cpp,
  player/src/main.cpp (SystemBackend), editor/src/editor_scene.cpp (how Play connects them).
Goal: game::raycast, game::playSound and the other physics/audio calls of the façade do the same in stok_player as in editor Play.
Deliverables: first check whether the gap is still open (a probe module calls raycast and playSound headless and reads the stats);
  if open, the player wires both backends through the shared gameplay_glue; the CLAUDE.md known-gap line is removed.
Acceptance:
  1. ctest --preset dev -R player_facade -> game.raycasts > 0 with a hit, audio voices started > 0, same counters as the editor run.
Out of scope: new façade functions. Human check: no.
Status: closed without code. The gap was already closed by decision 108 (player/src/main.cpp calls
  connectGameplay and connectGameplayAudio); physics_world_scenario (game.raycasts through the façade) and audio_runtime_scenario
  (game.sounds == 3, audio.runtime.played == 3) prove it and pass. Stale notes removed from CLAUDE.md and EDITOR_GUIDE.md.

TASK 13.2a: Color grading - DONE 2026-10-28 (decision 125; Grading: 6/6; no golden scene and LUT not per volume, see the decision; human check of the look open)
Read first: engine/src/render/post.cpp, shaders/post.slang, decision 037, engine/src/render/quality.cpp.
Goal: the look of a game can be graded without touching shaders.
Deliverables: 3D LUT from a `.cube` file (cooked to a 32^3 RGBA16F texture, engine:// default = identity), white balance,
  lift/gamma/gain, saturation, contrast, applied after tonemapping; cvars render.grading.*; component PostVolume (global, or a box with a
  blend distance; the camera blends the volumes by weight) so a level or an area has its own look; reflected so the Inspector edits it.
Acceptance:
  1. ctest --preset dev -R "Grading:" -> identity LUT is a no-op within 1/255, .cube parser (size, domain, comments, errors), volume weights.
  2. golden test scene `grading` (a warm LUT and a box volume) matches; render.grading.enabled=0 gives the current goldens.
Human check: yes (looks).

TASK 13.2b: Depth of field and motion blur - DONE 2026-10-29 (decision 129; goldens dof/motion_blur/dof_off; 1080p dof 0.19 ms, motion blur 0.41 ms; human check of the look and TAA ghosting open)
Read first: engine/src/render/post.cpp, motion_vectors.cpp, taa.cpp, decisions 092, 093.
Goal: the two camera effects every engine has, cheap enough for the medium preset.
Deliverables: DoF: circle of confusion from CameraComponent focusDistance/aperture/focalLength (physical, in metres), half-res gather
  with near/far separation, composite before TAA; motion blur: per-pixel blur along the existing motion vectors, tile max velocity,
  shutter cvar, the view model excluded; cvars render.dof.*, render.motion_blur.*; quality presets set them; GPU timings in stats.
Acceptance:
  1. golden test scenes `dof` and `motion_blur` (a camera move with --fixed-dt) match; both off = current goldens.
  2. perf harness (decision 079): each effect <= 0.6 ms at 1080p on the RTX 3060 Ti.
Human check: yes (looks, no ghosting with TAA).

TASK 13.3d: Physics in game code (custom movement) - DONE 2026-10-28 (decision 124; fast suite 866/866; overlap/sphere-cast glue and the probe-module air-strafe test are covered only by the bit-identical fullVelocity test)
Read first: engine/include/stok/physics/physics_world.hpp (characters, bodies, queries), engine/src/physics/physics_world.cpp
  (updateCharacter), engine/src/runtime/player_runtime.cpp (move), engine/include/stok/game/gameplay.hpp, engine/src/runtime/gameplay_glue.cpp,
  decisions 051, 065, 108, the installed Jolt header Jolt/Physics/Character/CharacterVirtual.h (rule 7).
Goal: a game can write any movement model (Quake/Source air strafe and bunny hop, Apex slide/wall run/momentum, a platformer, a vehicle-like
  ball) in its own code, and push, query and drive rigid bodies, without engine changes.
Deliverables:
  - CharacterController.customMovement (default false): when set the engine's player_move leaves that character alone except for
    stepping it with the velocity the game gave it.
  - PhysicsCharacterInput gets a full 3D velocity mode (vertical velocity kept, the game owns gravity and jumping); the old horizontal
    mode stays the default so nothing changes for existing projects.
  - Façade (stok/game/gameplay.hpp + Entity shortcuts): game::characterState(e) -> grounded / steep / air, ground normal, ground entity,
    velocity, crouched; game::moveCharacter(e, velocity) for the current tick; game::teleport(e, pos); game::setVelocity, game::velocity,
    game::addImpulse, game::addForce for RigidBody entities; game::sphereCast, game::overlapSphere, game::overlapBox (return entities,
    layer mask filter, ignore entity), game::raycastAll.
  - The default controller gets groundAcceleration, airAcceleration, friction (0 = today's instant behaviour, so defaults do not change),
    so a smoother player needs no code.
  - A fixed tick (sim.tick_rate) is documented as the place movement code runs (fixed update), like CS at 64/128.
  - stats game.physics_calls, physics.characters.custom; Tracy zone Game.Physics.
Constraints: game code still never sees Jolt types; every façade call accepts a dead entity; deterministic with --fixed-dt.
Acceptance:
  1. ctest --preset dev -R "Physics" -> 3D velocity mode keeps vertical speed, ground state after a jump, impulse changes a body's velocity
     by impulse/mass, overlap and sphere cast return the expected entities, acceleration 0 = old behaviour bit-identical.
  2. a probe module with a Source-style air-strafe controller (written in the test, about 50 lines): scripted strafe + mouse turn in the
     air gains horizontal speed over plain forward, bit-identical second run; player_character_scenario unchanged.
  3. ctest --preset dev -R "player_character_scenario|physics_world_scenario|level_scenario" -> unchanged results.
Out of scope: vehicles, ragdolls (13.4), network prediction. Human check: yes (does a custom controller feel responsive).

TASK 13.3a: Blend spaces - DONE 2026-10-29 (decision 130; doctest BlendSpace:, anim_events_scenario blend run; human check of a walk-run blend open)
Read first: engine/include/stok/anim/animator.hpp, engine/src/anim/animator.cpp, engine/src/runtime/animation_runtime.cpp, decision 070.
Goal: walk/run/strafe driven by one parameter pair instead of hand-made crossfades.
Deliverables: 1D and 2D blend spaces as a state kind of the state machine (samples at parameter points, 2D by triangulation, synced
  phase for locomotion), stored in the animation graph JSON, fed by the existing animation parameters; stats anim.blendspaces.
Acceptance:
  1. ctest --preset dev -R "BlendSpace:" -> weights sum to 1, a sample point plays that clip alone, 2D triangulation, phase sync.
  2. headless player run with a scripted speed change: anim.blendspaces > 0, zero errors.
Human check: yes (a walk-run blend looks smooth).

TASK 13.3b: Root motion - DONE 2026-10-29 (decision 131; doctest RootMotion:, per-state flag instead of per-clip)
Read first: engine/src/anim/clip.cpp, animator.cpp, engine/src/runtime/physics_runtime.cpp (CharacterController), decision 051.
Goal: animations that move the character (attacks, vaults, climbs) move it in the world, not only the mesh.
Deliverables: per-clip flag rootMotion; the root bone translation/yaw delta is extracted each update and removed from the pose, blended
  like the pose, and applied to the CharacterController (or the Transform when there is none); game::rootMotionDelta for game code.
Acceptance:
  1. ctest --preset dev -R "RootMotion:" -> a clip that walks 2 m moves the entity 2 m (within 1 cm) at any frame rate, looping clips
     accumulate, a blend of two clips blends the deltas.
Human check: no.

TASK 13.3c: Inverse kinematics - DONE 2026-10-29 (decision 132; doctest IK:, pure-function tests with a fake probe instead of the golden foot_ik scene)
Read first: animator.cpp, skeleton.hpp, physics_world.hpp (raycast), runtime/animation_runtime.cpp.
Goal: feet stand on slopes and steps; hands and heads reach for or look at a target.
Deliverables: two-bone IK (analytic, pole vector), look-at for a bone chain, foot IK (one raycast per foot through the physics world in
  the runtime glue, pelvis offset, weights), components IKTarget and FootIK editable in the Inspector; stats anim.ik.solves.
Acceptance:
  1. ctest --preset dev -R "IK:" -> reachable targets reached within 1 mm, unreachable ones fully stretched toward the target, pole respected.
  2. golden test scene `foot_ik` (a character on a slope) matches.
Human check: yes (feet on stairs).

TASK 13.4: Ragdolls - DONE 2026-10-29 (decision 133; doctest Ragdoll:, ragdoll_scenario instead of an enemy_scenario edit: needs --headless-vulkan; human check open)
Read first: physics_world.hpp/.cpp, the installed Jolt headers Jolt/Physics/Ragdoll/Ragdoll.h and
  Jolt/Physics/Constraints/SwingTwistConstraint.h (rule 7), skeleton.hpp, animation_runtime.cpp.
Goal: any skinned character can fall as a ragdoll and blend back.
Deliverables: a ragdoll description generated from the skeleton (capsules from bone lengths, swing-twist limits per bone kind,
  overridable in a .ragdoll JSON), game::ragdoll(entity, impulse) and game::endRagdoll, drive toward the animated pose (powered weight),
  the simulated pose copied to the skin every frame; stats physics.ragdolls, physics.ragdoll_bodies.
Acceptance:
  1. ctest --preset dev -R "Ragdoll:" -> body count matches the bones, limits valid, a dropped ragdoll rests above the floor within 5 s,
     deterministic with --fixed-dt.
  2. headless fps_game run where an enemy dies: physics.ragdolls == 1, zero errors.
Human check: yes (a death looks right).

TASK 13.5: Prefabs in the editor - DONE 2026-10-29 (decision 128; doctest Prefab + editor_smoke; no separate Open Prefab view: edit an instance, Apply; added children not kept; human check open)
Read first: engine/include/stok/scene/serialization.hpp (prefabs), editor/src/scene_editing.cpp, asset_browser.cpp, scene_panels.cpp,
  docs/EDITOR_TODO.md #8.
Goal: build once, place many times, change all of them at once.
Deliverables: Hierarchy right click "Create Prefab" (writes assets/<name>.prefab, the entity becomes an instance), prefab tiles in
  Assets, drag a tile into the viewport (placed at the picked point), instances marked in the Hierarchy, Open Prefab (edit it on its
  own), saving a prefab updates every instance and keeps per-instance overrides (Transform and changed fields), Unpack; undo for all
  of it; game::spawnPrefab in the façade.
Acceptance:
  1. ctest --preset dev -R "Prefab" -> override diff and apply round trip.
  2. ctest --preset dev -R editor_smoke -> --test-do create_prefab, place_prefab, edit and save the prefab: both instances change, the
     override stays.
Human check: yes.

TASK 13.6: Multi-selection, copy and paste - DONE 2026-10-28 (decision 126; doctest Multi-select + editor_smoke; no box select; human check of the feel open)
Read first: editor/src/scene_editing.cpp (selected_), gizmo.cpp, scene_panels.cpp, docs/EDITOR_TODO.md #2 #7.
Goal: the editor basics everyone uses in the first hour.
Deliverables: Ctrl/Shift click in the Hierarchy and the viewport, box select in the viewport, gizmo at the selection centre, the
  Inspector shows shared components (an edit applies to all, mixed values marked), Delete/Duplicate on all, Ctrl+C/Ctrl+V through the
  system clipboard as prefab JSON (works between scenes and editor instances), each action one undo step.
Acceptance:
  1. ctest --preset dev -R editor_smoke -> select 3, move, undo, copy, paste into another scene; count and positions checked.
Human check: yes.

TASK 13.7: Material editor - DONE 2026-10-29 (decision 134; editor_smoke; preview is ImGui-drawn not offscreen; human check open)
Read first: engine/include/stok/asset/material_asset.hpp, material_loader.hpp, decisions 024, 030, editor/src/asset_browser.cpp,
  docs/EDITOR_TODO.md #10.
Goal: make and change materials without editing text files.
Deliverables: Assets > Create > Material; double click opens a Material panel (every parameter of the PBR material, colour pickers,
  texture slots with an asset picker and drag, alpha mode, double sided), a live preview sphere rendered offscreen, edits hot reload
  into the scene, undo; dropping a material on an entity in the viewport assigns it. No node graph.
Acceptance:
  1. ctest --preset dev -R editor_smoke -> create a material, set base colour and a texture, assign by drop; the saved .material file
     holds the values and the scene screenshot changes colour.
Human check: yes.

TASK 13.8: Localization - DONE 2026-10-29 (decision 127; doctest Loc: + player_smoke game.language=de/xx; no Project Settings language list, human check of a menu switch open)
Read first: engine/src/runtime/ui_runtime.cpp, engine/src/game/gameplay.cpp, engine/src/game/data_store.cpp, decision 071.
Goal: one game, several languages, switchable at run time.
Deliverables: string tables project://loc/<lang>.json (key -> text, {0} placeholders, plural forms one/other), cvar game.language,
  fallback language in the project file, game::tr(key, args...), RmlUi text written as {{tr:key}} replaced on load and on a language
  change, missing keys logged once and shown as the key; the default font covers Latin-1, a project font covers other scripts;
  Project Settings shows the language list; stats loc.keys, loc.missing.
Acceptance:
  1. ctest --preset dev -R "Loc:" -> lookup, fallback, placeholders, plurals, bad JSON refused.
  2. headless player run with --set game.language=de: the menu text is German (run value), loc.missing == 0.
Human check: yes (switch the language in a menu).

TASK 13.9: Audio spaces - DONE 2026-10-30 (decision 135; ctest -R Audio 13/13 incl. reverb decay, Doppler 1/0.9, occluded voice half as loud, no-click step limit; fast 927/927; listening check open)
Read first: engine/include/stok/audio/audio_mixer.hpp (the "Not done" line), engine/src/audio/audio_mixer.cpp, decision 056,
  runtime/audio_runtime.cpp.
Goal: rooms, distance and walls sound right.
Deliverables: effects on buses (reverb: a Freeverb-type algorithm with room size, damping, wet; a one-pole low-pass), component
  ReverbZone (box or sphere, blend distance, sends to a reverb bus), Doppler from listener and source velocity (pitch, clamped),
  occlusion (one raycast per spatial voice at a cvar rate, low-pass + gain when blocked); cvars audio.doppler.*, audio.occlusion.*;
  stats audio.effects.*.
Acceptance:
  1. ctest --preset dev -R "Audio" -> the reverb impulse response decays, Doppler pitch for a known speed, an occluded voice is quieter,
     no clicks (sample-to-sample step limit) when a zone or the occlusion changes.
Human check: yes (listen).

TASK 13.10: Engine manual (PDF) - DONE 2026-10-30 (decision 136; 69-page PDF; manual_coverage 0 missing of 12 modules, 82 facade functions, 151 cvars, 23 components; ctest -L slow -R manual_examples 12/12 checks pass; fast 927/928, crash_scenario flaked under -j4 and passes alone; human check open)
Read first: every docs/*.md, docs/SDK.md, docs/EDITOR_GUIDE.md, the tutorial pages, engine/include/stok/**, docs/decisions/INDEX.md.
Goal: one document that explains every feature of the engine; a reader who works through it can use ALL of them.
Deliverables: docs/manual/manual.html, one styled source with chapters: install and the SDK; the editor; projects and files; entities
  and components; game code and the façade (every function in stok/game/gameplay.hpp with an example); scenes, levels, prefabs and
  saves; input; physics and the character; animation (state machines, blend spaces, root motion, IK, ragdolls); audio; navigation;
  UI and localization; rendering, lighting, lightmaps, probes, particles, decals, fog and every post effect with its cvars; quality
  presets; materials; assets and the cooker; debugging (console, cvars, stats, Tracy, debug draw, crash reports); exporting a game;
  a cvar reference generated from the registry; a command-line reference. tools/make_manual.py prints it to
  docs/manual/Stokbrot_Engine_Manual.pdf with headless Edge (msedge --headless --print-to-pdf, no new dependency). Code examples are
  <pre data-file> blocks built against the SDK, like tests/tutorial_scenario.py.
Constraints: written for game makers, not engine developers; every statement checked against the code (rule 3).
Acceptance:
  1. python tools/make_manual.py -> the PDF exists with a table of contents and page numbers.
  2. python tests/manual_coverage.py -> every public header module, every gameplay.hpp function, every cvar and every reflected
     component is named in the manual (otherwise it lists the missing ones and fails).
  3. ctest -L slow -R manual_examples -> every code example builds at /W4 /WX against the SDK and runs headless with zero errors.
Human check: yes (read it, follow one chapter from zero).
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