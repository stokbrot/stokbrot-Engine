# Decision index

One line per decision: number, title, status. Full notes are in this folder. Nothing is deleted; superseded notes stay.

| No. | Title | Status |
|---|---|---|
| [001](001-windows-primary-platform.md) | Windows is the primary platform | accepted |
| [002](002-naming-stok.md) | Engine naming: stok | accepted |
| [003](003-hello-triangle-sample.md) | Pre-engine triangle kept as samples/hello_triangle | accepted |
| [004](004-build-presets-and-vcpkg.md) | Presets, Ninja + MSVC, VS-bundled vcpkg | accepted |
| [005](005-dependency-check.md) | Dependency check: tools/check_deps.py | accepted |
| [006](006-project-file-format.md) | Project file format and version rule | accepted |
| [007](007-phase-1-order-and-logging.md) | Phase 1 order and the logging design | accepted |
| [008](008-tracy-integration.md) | Tracy: public dependency, on-demand, off in release | accepted |
| [009](009-cvar-design.md) | CVars: per-layer values, instance registry, plain-text config | accepted |
| [010](010-vfs-design.md) | VFS: strict paths, folder mounts with priorities, `--user-dir` | accepted |
| [011](011-main-loop-and-headless-window.md) | Main loop: integer fixed-step clock, window state from events, headless = dummy driver | accepted |
| [012](012-input-device-layer.md) | Input: one event type, per-frame and per-tick views, physical keys, scripts replace devices | accepted |
| [013](013-gpu-device-private-vulkan.md) | GPU device: Vulkan stays private, volk + vk-bootstrap, own feature check, counted validation | accepted |
| [014](014-gpu-resources-vma.md) | GPU resources: VMA behind handles, own GPU memory tags, names required, leaks counted | accepted |
| [015](015-frames-deletion-queue.md) | Frames: timeline semaphore, 2 slots, deletion queue per slot, retire instead of destroy | accepted |
| [016](016-renderer-facade-offscreen-screenshot.md) | Renderer facade owns the frame and an offscreen sRGB target; PNG via stb; golden compare is a tool plus a core function | accepted |
| [017](017-swapchain-presentation.md) | Swapchain owned by GpuDevice; target follows the window; tests use real hidden Vulkan windows | accepted |
| [018](018-pipeline-builder-shaders-cache.md) | Pipeline builder and shader loading inside the gpu module; shaders live in engine_assets; one disk pipeline cache | accepted |
| [019](019-upload-path-vertex-pulling.md) | Synchronous staging upload; meshes pulled by buffer address with push constants; CCW front faces with a y-flipping projection | accepted |
| [020](020-depth-reversed-z-camera.md) | Reversed-Z with a D32 depth buffer, camera matrices written by hand, GLM in the public API | accepted |
| [021](021-bindless-textures-and-hdr-target.md) | One bindless texture table, RGBA16F scene target blitted to the 8-bit target, GPU pass timing by timestamp queries | partly superseded by 037 (blit step) |
| [022](022-imgui-overlay-custom-backend.md) | Dear ImGui is a public dependency with a custom renderer backend drawing through a UNORM view | accepted |
| [023](023-asset-pipeline.md) | Asset pipeline: module `asset` above render, DirectXTex with our own `.stok` payload, Sponza fetched not committed | accepted |
| [024](024-material-sub-assets.md) | Material payload and derived sub-asset GUIDs | accepted |
| [025](025-async-asset-loading.md) | Async loading: jobs read, the main thread uploads, states change only in update() | accepted |
| [026](026-scene-runtime-layering.md) | `scene` stays core-only, `runtime` is the glue | accepted |
| [027](027-reflection-registry.md) | Own `stok::TypeRegistry` for reflection | accepted |
| [028](028-scene-file-format.md) | Scene file format: JSON, `stok.scene` version 1 | accepted |
| [029](029-render-graph-v1.md) | Render graph v1: a per-frame planner, private to the render module, that derives every barrier from declared uses | accepted |
| [030](030-materials-in-per-frame-buffers.md) | Materials are records in per-frame-slot storage buffers, addressed by index from a per-draw record | accepted |
| [031](031-lit-view-and-generated-tangents.md) | The lit PBR view is the default; unlit views stay for the goldens; the cooker generates missing tangents | accepted |
| [032](032-depth-prepass-and-early-tests.md) | The depth pre-pass is on by default; the lit shader has two entry points; overdraw is counted with an atomic | accepted |
| [033](033-gpu-layer-compute-views-and-probes.md) | Compute, array and cube images, views, samplers and depth bias live in the GPU module; tests reach them through probes | accepted |
| [034](034-cascaded-shadow-maps.md) | Cascaded shadow maps: 4 cascades in one D32 array, sphere fit with texel snap, bias in the lit shader | accepted |
| [035](035-shadow-atlas.md) | Spot and point shadows: one D32 atlas of square tiles, perspective projections, planned on the CPU, biases in world space | accepted |
| [036](036-sky-and-ibl.md) | Sky and IBL: eager compute-baked cube maps, split-sum with multiple-scattering compensation, recomputed only on change | accepted |
| [037](037-post-chain.md) | Post chain: a compute histogram and bloom chain, then one full-screen tonemap draw into the sRGB target; only for lit views | accepted |
| [038](038-view-model-pass.md) | View-model pass: owner-only draws are drawn last in a squeezed depth range with their own projection | accepted |
| [039](039-debug-views.md) | Debug views: one list, the lit shader shows the material values, three views stay on the unlit shader | accepted |
| [040](040-imgui-docking.md) | Dear ImGui with the docking feature, one input bridge in the render module | accepted |
| [041](041-project-templates.md) | Project templates are plain folders; creation is a CLI job of the editor | accepted |
| [042](042-viewport-in-the-window-target.md) | The viewport is a rectangle of the window-sized target, shown through a transparent panel | accepted |
| [043](043-picking-with-the-id-view.md) | Picking renders the scene once as entity ids, only when the user clicks | accepted |
| [044](044-play-by-scene-text.md) | Play-in-editor stores the scene as text | accepted |
| [045](045-console-reads-a-log-ring.md) | The Console reads a ring in the log module | accepted |
| [046](046-action-map-contexts.md) | Actions are a JSON ActionMap evaluated once per frame | accepted |
| [047](047-debug-draw-collector-in-core.md) | Debug drawing: a CPU collector in core, drawn by the renderer from spans | accepted |
| [048](048-jolt-behind-a-physics-world.md) | Jolt 5.6.0 sits behind PhysicsWorld, single-threaded, with a layer matrix of our own | accepted |
| [049](049-physics-queries-and-surfaces.md) | Physics queries return plain structs; surfaces are per-body names resolved to indices | accepted |
| [050](050-physics-contact-events-per-body-pair.md) | Contact events are Begin/End per body pair, collected during step() and polled afterwards | accepted |
| [051](051-character-controller-on-character-virtual.md) | The character controller is Jolt CharacterVirtual behind PhysicsWorld, driven by a velocity input | accepted |
| [052](052-camera-rig-in-core-with-a-probe.md) | The camera rig is pure maths in core; collision comes in as a CameraProbe | accepted |
| [053](053-own-animation-runtime.md) | Own animation runtime in `stok/anim/` instead of ozz | accepted |
| [054](054-skin-and-clips-in-the-model-asset.md) | Skeleton, skin stream and clips live inside the model asset | accepted |
| [055](055-gpu-skinning-as-a-compute-pre-pass.md) | GPU skinning is a compute pre-pass that writes deformed vertices | accepted |
| [056](056-software-audio-mixer-with-sdl-output.md) | The audio mixer is software and device-independent; SDL only supplies the output | accepted |
| [057](057-navigation-recast-detour.md) | Navigation is a `nav` module over Recast (solo navmesh) and Detour, one agent size per mesh | accepted |
| [058](058-nav-crowd-steers-character-controller.md) | The crowd only steers: the character controller stays the one that moves | accepted |
| [059](059-phase-8-game-module-and-data-instead-of-lua.md) | Phase 8 without scripting: a hot-reloadable C++ game module, data-driven content, reflection, a gameplay façade | accepted |
| [060](060-engine-as-a-shared-library.md) | The engine is a DLL: one copy of the state, STOK_API on everything public | accepted |
| [061](061-game-module-interface.md) | Game modules: one C entry point, a table, checks before any code runs | accepted |
| [062](062-module-hot-reload.md) | Module hot reload: shadow copy per load, values through reflection, the old module comes back on failure | accepted |
| [063](063-data-reflection.md) | Reflection for data: plain structs, lists and nested structs, JSON in and out, unregister | accepted |
| [064](064-data-store.md) | Data store: `project://data/*.json` loaded through reflection, reloaded by polling, independent of module reload | accepted |
| [065](065-gameplay-facade.md) | Gameplay façade: free functions over integer handles, backends as hooks, callbacks cleared on module reload | accepted |
| [066](066-phase-9-plan.md) | Phase 9 plan: wire the Phase 7 systems first, CC0 art, RmlUi, folder export, short slice | accepted |
| [067](067-physics-in-the-world.md) | Physics in the world: Collider/RigidBody components, PhysicsRuntime in `runtime`, the player forwards events | accepted |
| [068](068-player-character-and-camera.md) | Player character and camera: PlayerRuntime in `runtime`, components CharacterController and PlayerCamera | accepted |
| [069](069-audio-in-the-player.md) | Audio in the player: AudioRuntime in `runtime`, sound table at project://sounds/sounds.json, Ogg through stb_vorbis | accepted |
| [070](070-animation-in-the-world.md) | Animation in the world: AnimatorComponent + AnimationRuntime in `runtime`, controllers at project://anim/<name>.json | accepted |
| [071](071-game-ui-rmlui.md) | Game UI: RmlUi in `runtime`, drawn by a generic `UiLayer` through the renderer's `ui_rml` pass | accepted |
| [072](072-settings-and-menus.md) | Settings and menus: generic UI events, a façade system backend, user layer saved on Back and Quit | accepted |
| [073](073-save-load.md) | Save games: scene text of tagged entities plus a key/value progress store, versioned with a migration chain | accepted |
| [074](074-weapon.md) | Weapon: hitscan from the camera, state in a component on the player, numbers in a data file, recoil as a recoverable look kick | accepted |
| [075](075-enemy-ai.md) | Enemy AI: the navmesh is built in memory from static boxes, a `NavAgent` component bridges the crowd to characters, the decisions live in fps_game | accepted |
| [076](076-level-ambush-objective.md) | The level is generated from a script, the ambush is data-driven, a corpse has no body | accepted |
| [077](077-folder-export.md) | Folder export: cooked project beside the player, launched by stok_launch.txt | accepted |
| [078](078-phase-10-plan.md) | Phase 10 plan: measure first, fix the shader, then the full GPU-driven roadmap | accepted |
| [079](079-perf-harness.md) | Perf harness: recorder, overlay, benchmarks, editor panel | accepted |
| [080](080-pixel-shader-pointers.md) | Lit shader reads scene, draw, material and light data through pointers | accepted |
| [081](081-gpu-scene.md) | GPU scene: persistent instance table and a mesh arena | accepted |
| [082](082-frustum-culling.md) | CPU frustum culling of colour-pass draws (Task 10.3a) | accepted |
| [083](083-gpu-culling-indirect-draws.md) | GPU frustum culling and indirect draws (Task 10.3b) | accepted |
| [084](084-hiz-occlusion-culling.md) | Hi-Z occlusion culling (Task 10.4) | accepted |
| [085](085-level-of-detail.md) | Level of detail selection (Task 10.5) | accepted |
| [086](086-meshlets.md) | Meshlets with a fallback (Task 10.6) | accepted |
| [087](087-no-parallel-recording-yet.md) | Parallel recording and render thread: measured, not built (Task 10.7) | not built (measured only) |
| [088](088-no-streaming-yet.md) | Async transfer and mip streaming: measured, not built (Task 10.8) | not built (measured only) |
| [089](089-pipelines-at-startup.md) | Pipeline pre-creation: already at startup, now measured (Task 10.9) | accepted |
| [090](090-frame-limiter.md) | Frame limiter (Task 10.10) | accepted |
| [091](091-phase-11-plan.md) | Phase 11 plan: advanced visuals behind cvars and quality presets | accepted |
| [092](092-motion-vectors.md) | Motion vectors from depth plus a pass for the draws that move; Halton jitter in the scene record | accepted |
| [093](093-taa.md) | TAA as one compute pass between scene and post, two ping-pong histories, on in medium/high/ultra | accepted |
| [094](094-render-scale-fsr.md) | Render scale: TAA upscales, FSR 1 EASU only without TAA, RCAS after the tonemap | accepted |
| [095](095-clustered-lights.md) | Clustered lights: a 16x9x24 froxel grid built by a compute pass, on by default | accepted |
| [096](096-decals.md) | Decals: box-projected, listed per cluster by the light_clusters pass, applied in the lit shader | accepted |
| [097](097-gpu-particles.md) | GPU particles: one pool with a free list, compute emit/simulate/compact, one indirect billboard draw after the opaque scene | accepted |
| [098](098-gtao.md) | GTAO: half-resolution ground-truth AO from the pre-pass depth, multiplied into the ambient and image-based light | accepted |
| [099](099-editor-auto-cook.md) | Editor auto-cook: a background thread runs stok_cooker as a subprocess, finished assets are hot-reloaded | accepted |
| [100](100-reflection-probes.md) | Reflection probes: baked box probes in a cube array, parallax-corrected in the lit shader | accepted |
| [101](101-editor-fast-cook.md) | Editor cooks are fast (editor quality), visible (JSON-lines progress) and cancellable | accepted |
| [102](102-ssr.md) | Screen-space reflections: inline Hi-Z march in the lit shader, previous-frame colour, off by default | accepted |
| [103](103-lightmap-uvs.md) | Lightmap UVs: xatlas in the cooker, a separate uv1 stream, one atlas per model | accepted |
| [104](104-lightmap-baker.md) | Lightmap baker: GPU path tracer on ray queries, opt-in device, RGBE to BC6H through the cooker | accepted |
| [105](105-lightmaps-runtime.md) | Lightmaps at runtime | accepted (Task 11.9c) |
| [106](106-volumetric-fog.md) | Volumetric fog | accepted (Task 11.10) |
| [107](107-lightmap-fixes.md) | Lightmap fixes | accepted (fixes to Tasks 11.9b and 11.9c) |
| [108](108-shared-gameplay-glue.md) | Shared gameplay glue for the player and the editor's Play | accepted (editor round 2) |
| [109](109-editor-primitives-and-scene-files.md) | editor scene files, Play in Player, primitives | accepted |
| [110](110-phase-12-plan.md) | Phase 12 plan: shipping | accepted (Task 12.0) |
| [111](111-crash-reports.md) | Crash reports | accepted (Task 12.3) |
| [112](112-pak-archive.md) | Pak archive (.stokpak) | accepted (Task 12.1a) |
| [113](113-export-pak-zip.md) | Export: pak, zip, read-only folder | accepted (Task 12.2) |
| [114](114-engine-sdk.md) | Engine SDK (install, package, templates) | accepted (Task 12.4) |
| [115](115-module-parts.md) | Module parts | accepted (Task U7) |
| [116](116-code-menu-build.md) | Code menu and in-editor build | accepted (Task U7) |
| [117](117-behaviour-components.md) | Behaviour components (stok/game.hpp) | accepted (Task G1) |
| [118](118-build-on-save.md) | Build on save | accepted (Task G2) |
| [119](119-one-project-kind.md) | One project kind | accepted (Task H1) |
| [120](120-ui-documents.md) | UI documents without hand work | accepted (Task H3) |
| [121](121-levels.md) | Switching levels | accepted (Task H4) |
| [122](122-sdk-preset.md) | One-command SDK (preset sdk) | accepted (Task H5) |
| [123](123-phase-13-engine-features.md) | Phase 13: engine features, what is game dependent, what is not planned | accepted (Phase 13 plan) |
| [124](124-game-physics-custom-movement.md) | Physics in game code: custom movement on the fixed tick | accepted (Task 13.3d) |
| [125](125-color-grading.md) | Color grading in the post chain | accepted (Task 13.2a) |
| [126](126-editor-multi-selection.md) | Editor multi-selection, grouped undo, clipboard as prefab JSON | accepted (Task 13.6) |
| [127](127-localization.md) | Localization: string tables, game.language, {{tr:key}} in RmlUi | accepted (Task 13.8) |
| [128](128-prefabs.md) | Prefabs in the editor: PrefabInstance, override merge by path | accepted (Task 13.5) |
| [129](129-camera-effects.md) | Depth of field and motion blur: compute passes before TAA | accepted (Task 13.2b) |
| [130](130-blend-spaces.md) | Blend spaces: 1D/2D weights, phase-synced playhead, `blend` key in controller JSON | accepted (Task 13.3a) |
| [131](131-root-motion.md) | Root motion: per-state flag, per-stretch extraction, applied via Transform/controller/game code | accepted (Task 13.3b) |
| [132](132-inverse-kinematics.md) | Inverse kinematics: two-bone + pole, look-at chain, foot IK via a ground probe callback | accepted (Task 13.3c) |
| [133](133-ragdolls.md) | Ragdolls: skeleton-generated capsules + swing-twist limits, `.ragdoll` overrides, `game::ragdoll/endRagdoll`, powered drive | accepted (Task 13.4) |
| [134](134-material-editor.md) | Material editor panel, `.mat` source shared with the cooker, `MeshRenderer::material` override, drop on viewport | accepted (Task 13.7) |
| [135](135-audio-spaces.md) | Audio spaces: per-voice occlusion low-pass, Doppler, one reverb return fed by `ReverbZone`, raycast occlusion probe | accepted (Task 13.9) |
| [136](136-engine-manual.md) | Engine manual: HTML source printed to PDF by headless Edge, cvar/component reference generated from `--dump-reference`, coverage and example tests | accepted (Task 13.10) |
