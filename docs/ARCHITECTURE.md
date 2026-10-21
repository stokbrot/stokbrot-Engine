# Architecture

What exists **today** (Phase 2 in progress: Tasks 2.1 to 2.8 done). Planned structure lives in `docs/engine_roadmap_v2.pdf`; this page is
updated whenever structure changes (CLAUDE.md rule 10). Naming and style: [CONVENTIONS.md](CONVENTIONS.md).

## Repository layout

```
CMakeLists.txt  CMakePresets.json  vcpkg.json  THIRD_PARTY_NOTICES.md  CLAUDE.md
cmake/             StokTargetDefaults.cmake (warnings, ASan), StokShaders.cmake (Slang -> SPIR-V)
engine/
  include/stok/    PUBLIC API: core/  (export, version, log, assert, crash, profile, cvar, vfs, memory, handle, jobs,
                   frame_clock, frame_stats, project, image), platform/ (window, input, input_script, input_trace), gpu/ (gpu_device, gpu_resources) and render/ (renderer, camera, test_scene)
  src/             private implementation, mirrors include/ without the stok/ prefix
editor/            stok_editor program (placeholder: prints the engine version)
player/            stok_player program: the observability harness (see below)
cooker/            stok_cooker program (placeholder: prints the engine version)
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
Not there yet (created by their tasks): `templates/`, `.cache/`, modules other than `core`, `platform`, `gpu` and `render`.

## Targets and what links what

| Target | Kind | Links | Notes |
|---|---|---|---|
| `stok_engine` (`stok::engine`) | static library | nlohmann_json, spdlog, enkiTS, SDL3, volk, vk-bootstrap, VMA, stb (PRIVATE); GLM (PUBLIC: `glm::mat4` is in `camera.hpp`); Tracy client (PUBLIC, only if `STOK_TRACY`) | `include/` is the only PUBLIC include dir; `src/` is PRIVATE. Becomes a shared library in Task 8.4 (`STOK_API` is already on every public symbol). |
| `stok_player` | executable | `stok::engine` | depends on `stok_shaders` |
| `stok_editor` | executable | `stok::engine` | depends on `stok_shaders` |
| `stok_cooker` | executable | `stok::engine` | |
| `stok_tests` | executable | `stok::engine`, doctest, nlohmann_json | one ctest entry per test case |
| `stok_shaders` | custom target (ALL) | | compiles `shaders/*.slang` |
| `stok_engine_assets` | custom target (ALL) | | copies `engine_assets/` to `build/<preset>/bin/engine_assets` |
| `stok_golden_compare` | executable (test tool) | `stok::engine` | compares two PNGs; see "Rendering and golden images" |
| `check_deps` | custom target | | runs `tools/check_deps.py` |
| `hello_triangle` | executable (sample) | GLFW, GLM, Vulkan | off in the `release` preset |

All own targets get `stok_target_defaults()`: `/W4 /WX /permissive- /Zc:__cplusplus /utf-8`, plus ASan when
`STOK_ASAN=ON`. The sample is exempt from `/WX`.

## Module dependencies

Allowed direction (CLAUDE.md rule 6): `core -> platform -> gpu -> render`; `scene`, `physics`, `audio`, `anim`,
`script` depend on `core` only; the renderer never includes scene/ECS headers; editor and player depend on
everything and nothing depends on them. `core`, `platform`, `gpu` and `render` exist so far.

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
| `check_deps`, `check_deps_self_test` | the dependency check on the repository, and its 27 built-in cases |
| `FrameStats: ...` (6), `Project: ...` (11), `Log: ...` (11), `Assert: ...` (7), `CVar: ...` (25), `Vfs: ...` (15), `Memory: ...` (20; 18 in release, where two assert-only cases are compiled out), `Handle: ...` (14, incl. a seeded 200,000-step model test), `Jobs: ...` (17), `FrameClock: ...` (14), `Window: ...` (12, headless, with synthetic SDL events), `Input: ...` (17), `InputScript: ...` (8), `InputTrace: ...` (4), `SDL input: ...` (8, incl. all 97 keys and a virtual gamepad), `GpuDevice: ...` (9), `GpuResources: ...` (10) and `GpuFrames: ...` (8, one more is `(slow)`: 10,000 frames), all on the real GPU, `Renderer: ...` (6, on the real GPU), `Camera: ...` (7, matrix maths, no GPU), `Depth: ...` (4, depth buffer, draw-order independence, culling and the axis convention scene on the real GPU), `Pipeline: ...` (6, shaders, pipeline builder and cache on the real GPU), `GpuSwapchain: ...` (10, hidden Vulkan windows on the real GPU: resize stress, minimize/restore, present modes; one more is `(slow)`: 3000 frames of random resizes), `Image: ...` (5) |
| `golden_clear_color` | `tests/golden/golden_check.py`: `player --screenshot` of a known clear colour, the test triangle (cold and warm pipeline cache), the test cube and the three Task 2.8 scenes (`overlap_a`, `overlap_b`, `convention`), decoded and checked pixel by pixel, then `stok_golden_compare` against the committed golden image, plus the tool's mismatch, tolerance, size and error exit codes |
| `jobs_benchmark_quick` | `stok_jobs_benchmark --quick`: a fast pass that checks threaded results against a plain loop (the real benchmark is run by hand) | doctest unit tests, one entry per test case |
| `player_smoke` | runs the real player: exit codes, stats file, `--project`, `--log` / `--log-level`, cvar layers (`--set`, project.cfg, `user://user.cfg`, `--save-config`), `user://` paths, default user folder |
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

The device layer turns keyboard, mouse and gamepad activity into state. (The action layer, "Jump" instead of "Space", is Task 7.1.)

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

## GPU device (`stok/gpu/gpu_device.hpp`)

`GpuDevice::create(config, &error)` makes the Vulkan instance, picks a physical device and creates the logical device with one
graphics queue; the destructor waits for the GPU, then destroys device, debug messenger and instance. **Vulkan stays private**
(decision 013): the public header has no Vulkan type, only `GpuDeviceConfig`, `GpuDeviceInfo` (name, type, API version, driver,
whether validation is really on) and the counters. Vulkan is loaded at run time by **volk**; instance and device come from
**vk-bootstrap** (both 1.4.363, matching the SDK). Only one `GpuDevice` may exist at a time. The Vulkan loader is loaded on the
first `create()` and stays loaded until the process ends (vk-bootstrap caches its function pointers).

- **Requirements:** Vulkan 1.3 and the features in `gpuRequiredFeatures()`: `samplerAnisotropy`, `shaderInt64` (1.0),
  `shaderDrawParameters` (1.1), `bufferDeviceAddress`, `scalarBlockLayout`, `timelineSemaphore`, `descriptorIndexing`,
  `runtimeDescriptorArray`, `descriptorBindingPartiallyBound`, `descriptorBindingVariableDescriptorCount`,
  `descriptorBindingSampledImageUpdateAfterBind`, `shaderSampledImageArrayNonUniformIndexing` (1.2), `dynamicRendering`,
  `synchronization2` (1.3). The engine checks this table itself for every device and prefers discrete > integrated > virtual > CPU;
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
- **Textures, bindless table, HDR target, GPU timing (Tasks 2.9 to 2.12a, decision 021).** `Renderer::createTexture(TextureData, name)` uploads through `GpuDevice::uploadToImage` (staging buffer, mip chain by blits, shader-read layout; `mipLevelCount`) and returns a `TextureHandle`; colour textures are `Rgba8Srgb`, data textures `Rgba8Unorm`. All textures sit in one descriptor array `textures[256]` (set 0, PARTIALLY_BOUND + UPDATE_AFTER_BIND); set 1 holds the five `SamplerKind` samplers (`Nearest, LinearNoMips, Trilinear, Anisotropic, LinearMipNearest`; `render.max_anisotropy`). `QuadDraw` / `RenderView::quads` draw textured quads (`shaders/textured.slang`, 80-byte push constants: mvp, uv scale, texture index); freed slots are reused two frames later. The scene renders into an `R16G16B16A16_SFLOAT` image (`renderer.hdr`) and a `vkCmdBlitImage2` writes it into the 8-bit target; `readLastHdrCapture` reads the float values. `GpuDevice::beginPass(name)/endPass()` add debug labels and timestamp queries (per frame slot, max 8 passes); the renderer's passes are `scene`, `blit`, `ui`, `present`; `passTimes()` / stats `gpu.pass.<name>.us`, `.avgUs`, `gpu.pass.total.us`, `gpu.timestamps`. Stats `render.textures`, `render.quads`, `render.hdrBytes`. Goldens `textured_mips_128x96.png`, `bindless_8_128x96.png`; doctests in `texture_tests.cpp`, `pass_timing_tests.cpp`.
- **UI overlay (Task 2.12b, decision 022).** `RendererConfig::ui` (cvar `render.ui`) creates a Dear ImGui context (theme: `stok/render/ui_theme.hpp`, `applyUiTheme()`); `RenderView::ui` is called each frame between `NewFrame` and `Render` (cvar `render.ui_test_window` shows `drawUiTestWindow()`). The custom backend draws in the `ui` pass after the blit with `shaders/ui.slang` (vertex pulling from a per-frame-slot upload buffer, 16-bit indices, one scissor and push-constant block per draw, font atlas as a bindless texture) into a UNORM view of the target (the target is then created with MUTABLE_FORMAT and colour-attachment usage). Stats `render.ui`, `render.uiDraws`, `render.uiVertices`. No input reaches ImGui yet. Golden `ui_320x200.png`; doctests `Ui: ...` and `Shutdown: ...` in `tests/render/ui_tests.cpp`.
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

## The player (observability harness)

`stok_player [options]`: opens a window (or, with `--headless`, a window on SDL's dummy driver) and runs the main loop described above.
Every automated run passes `--headless`; a plain run opens a real window that stays until it is closed or Ctrl+C.

| Flag | Meaning |
|---|---|
| `--headless` | no display: SDL's dummy video driver |
| `--headless-vulkan` | `--headless`, and create the Vulkan device and the renderer (no swapchain) for the run, destroyed before the stats are written; `--screenshot` does the same; non-headless runs also create the device, renderer and swapchain and present (Task 2.5) |
| `--frames N` | run exactly N rendered frames, then exit; without it, run until the window closes or Ctrl+C |
| `--relative-mouse` | hide and capture the pointer, raw unaccelerated motion; a hand-check tool (docs/HUMAN_CHECKS.md), recorded as `run.relativeMouse` |
| `--fixed-dt SECONDS` | advance the clock by a constant frame time instead of real time (deterministic, no sleeping; 0 < dt <= 10) |
| `--stats PATH` | write the stats JSON (below) |
| `--project PATH` | open a project: a `.stokproj` file or a folder with exactly one |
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
{ "schemaVersion": 1, "engineVersion": "0.1.0",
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
