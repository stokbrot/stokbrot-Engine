# Conventions

One page. If code and this page disagree, fix whichever is wrong in the same change.
Structure and commands live in [ARCHITECTURE.md](ARCHITECTURE.md); the reasons behind choices live in
[decisions/](decisions/000-template.md).

## Space, units and math

| Topic | Convention |
|---|---|
| Coordinate system | **Right-handed, Y up**. |
| Units | 1 unit = 1 meter. Angles in radians in code, degrees only in editor UI and files meant for humans. |
| Depth | **Reversed-Z**, depth range 0..1 (near plane maps to 1, far to 0; depth compare is `GREATER`). |
| Matrices | Column-major (GLM). Vulkan's clip space has Y pointing down; the camera projection handles the flip, not individual shaders. |
| Winding | Counter-clockwise seen from outside is the front face. With the projection flipping y, that is `VK_FRONT_FACE_COUNTER_CLOCKWISE` on screen too; back faces are culled. |
| Time | Gameplay runs on a fixed tick (default 60 Hz, project setting `fixedTickRate`); rendering interpolates. Durations in seconds as `double` or `float`, timings in stats in milliseconds. |

The depth, handedness and Y-flip rules are verified by Task 2.8: `tests/render/camera_tests.cpp` (the matrices: near maps to 1,
far to 0, up is -y in clip space, X right) and `tests/render/depth_tests.cpp` (the `convention` test scene on the GPU: +X red ends up
right of the origin, +Y green above it, +Z blue towards the viewer; draw order does not change the picture; only front faces show).
Build every projection with `stok/render/camera.hpp`; do not flip y or depth anywhere else.

## Color and textures

Color textures (albedo, emissive) are sRGB formats; data textures (normal, roughness, metalness, masks) are linear.
Lighting math happens in linear HDR; conversion to display happens once, at the end.

## Paths

Code never hard-codes file system paths. It uses virtual paths: `engine://` (engine-owned data), `project://`
(the open project), `user://` (settings, saves), `cache://` (cooked data, never committed). The virtual file
system is `stok::Vfs` (ARCHITECTURE.md): read and write through it, and ask it for a real path
(`resolveToDisk`) only when another library needs one. Path rules are strict and checked on every call: no `..`, no
absolute paths, no backslashes or colons, no Windows device names. User data goes to `user://`, derived data to `cache://`;
nothing writes into `engine://` or `project://` at run time.

## Naming

| Thing | Style | Example |
|---|---|---|
| Namespace | `stok` (sub-namespaces only when really needed) | `stok::Project` |
| Types (classes, structs, enums) | PascalCase, **no `Vge`/`Stok` prefix** | `FrameStats`, `InputScript` |
| Files | snake_case, matching the type | `frame_stats.hpp`, `input_script.cpp` |
| Functions and methods | camelCase | `writeJson()`, `shouldClose()` |
| Private members | camelCase with trailing underscore | `frameTimesMs_` |
| Parameters, locals | camelCase, no suffix | `fileOrFolder` |
| Compile-time constants, enumerators | UPPER_SNAKE | `PROJECT_EXTENSION`, `EXIT_USAGE` |
| Vulkan handles and types | leave as-is | `VkPipeline`, `VkDevice` |
| CMake targets | `stok_<name>` (alias `stok::<name>`) | `stok_engine` |
| Public macros | `STOK_` prefix | `STOK_API` |

Product names: engine **Stokbrot Engine**, repository folder and code prefix `stok`. Cooked assets `.stok`, packed
archives `.stokpak`, project files `.stokproj`.
Formatting is `.clang-format` (4 spaces, 100 columns); do not hand-format around it.

## Code layout

- Public API: `engine/include/stok/<module>/`, included as `#include "stok/core/project.hpp"`. Everything the
  editor, player, cooker, tests and game modules may use goes here, and every public class or function carries `STOK_API`.
  The engine is a DLL (decision 060): a struct with out-of-line member functions needs `struct STOK_API Name` (a link error "unresolved external" in a
  test or module means it is missing), and engine log categories are declared with `STOK_DECLARE_ENGINE_LOG_CATEGORY`. Identity of a type across
  binaries is its name (hash or `typeid`), never a counter (`entt::type_index`).
- Private code: `engine/src/<module>/`, mirroring the public layout. Never included from outside the engine.
- Modules and their allowed dependencies (CLAUDE.md rule 6) are enforced by `tools/check_deps.py`; the table lives
  in that script. Adding a module means adding it there.
- Third-party types stay out of public headers unless the library is part of the API on purpose (for example GLM
  math types). JSON, for example, is private to the engine.
- Own targets call `stok_target_defaults()`: warnings are errors (`/W4 /WX`). Never apply it to third-party code.
- Errors the caller can cause (bad file, bad input) are returned as values with a message that names the file;
  exceptions are not used for expected failures. Programmer errors use `STOK_ASSERT` (debug/dev builds only);
  use `STOK_VERIFY` for checks that must survive release builds. The condition of an assert is not evaluated in
  release, so it must have no side effects. Every message needs a format string, `""` if there is nothing to add.
- Log with `STOK_LOG_<LEVEL>(Category, "format {}", args)` (see ARCHITECTURE.md). Never `printf` diagnostics from
  engine code; a program's own one-line results on stdout (the player's `project:` line) are the exception.
  Errors the user can fix are `error`, recoverable surprises are `warn`, progress is `info`, noise is `debug`/`trace`.
- No new base classes, interfaces or "future-proof" layers unless a task's acceptance needs them (CLAUDE.md rule 2).

## Process output formats

- Player exit codes and the stats JSON schema are public contracts for scripts and tests: see ARCHITECTURE.md.
  Changing them means updating `tests/player_smoke.py` in the same change.
- Every new system gets a log category, a stats entry and Tracy zones (CLAUDE.md rule 9): `STOK_DEFINE_LOG_CATEGORY`,
  a counter or value in the stats file, and `STOK_PROFILE_ZONE("Class::function")` at the top of each hot or
  I/O-heavy entry point (never include Tracy directly; use `stok/core/profile.hpp`).

## Memory

Temporary data that lives for one frame comes from the `FrameArena` (no `new`, no `std::vector` in per-frame code). Many objects
of one type that come and go use an `ObjectPool<T>`. Containers that stay around are tagged with `TrackedAllocator<T, Tag>` so
memory shows up per system. Reserve before a hot loop (`vector::reserve`) so the loop itself never allocates; a test that wraps
it in `AllocationScope` and checks `count() == 0` is the proof. Never keep a pointer into the arena across `reset()`.

## Time and the main loop

Gameplay, physics and scripts advance in fixed ticks (`sim.tick_rate`), always by `1 / tickRate` seconds, never by the frame time. Anything
that must look smooth at any frame rate (camera, animation blending, rendered positions) uses the frame's `alpha` to interpolate between
the last two simulation states. Mouse look is applied once per rendered frame, not in a tick, or aiming feels laggy at high frame rates. A
test of time-dependent code uses `FrameClock` with integer nanoseconds, or `player --fixed-dt`, never the wall clock.

## Input

Read devices through `InputState`, never from SDL or the OS. Camera and UI use the **per-frame** view (`down`, `pressed`, mouse motion);
anything that changes the simulation uses the **tick** view (`consumeForTick()`), because a press that began and ended between two ticks must
still happen once. Treat the tick view as the only place a gameplay "button was pressed" is decided, and never poll `down()` alone to detect
a press inside a tick. Bind to physical keys (`Key::W`), not characters. Test input handling by playing a script and reading the trace
(`player --input-script ... --input-trace ...`), not by pushing keys by hand.

## Game code

Game modules include `stok/game.hpp` only (decision 117). A component is a plain struct; hooks `start/earlyUpdate/update/frame/event` are optional member functions taking `game::Entity self`, registered with `STOK_COMPONENT(Type, fields...)`. Engine components stay data only; cross-entity logic goes in systems (`systems.add`) or a manager component. Hooks must not keep `game::Entity` or engine pointers across frames beyond the entity handle itself.

## Jobs and threads

Parallel work goes through `stok::JobSystem` (`parallelFor`, `JobGroup`), never through ad-hoc `std::thread`s. Write the loop body so
that each index only touches its own data (or per-thread scratch indexed by `threadIndex`), then check that `jobs.single_threaded=true`
gives the same result: every new parallel system gets a test that compares the two. Do not hold a mutex while waiting for jobs, and
keep jobs short; jobs must not throw. Shared state a job reads must not change while the job runs.

## Handles

Systems hand out `Handle<Tag>` values, never raw pointers, for anything that can be destroyed while others still refer to it
(textures, meshes, sounds, bodies, entities seen from scripts). Declare `struct FooTag; using FooHandle = stok::Handle<FooTag>;` and
keep the objects in a `HandlePool<Foo, FooTag>`. Always check `get()` for `nullptr`: a stale handle is a normal situation, not a bug.
Do not keep a `Foo*` across frames when a `FooHandle` will do.

## Console variables

Every tunable value is a cvar, not a constant buried in code: `CVarRegistry::global().add("system.name", default,
"description", flags)`, registered once (a `static` in the system's .cpp, or in a registration function the program
calls). Names are `system.setting_name`: lowercase words, dots between system and setting, underscores inside a setting.
Use `CVAR_SAVED` for things a player changes in a settings menu, `CVAR_READ_ONLY` for startup-only values, a validator for
values with a valid range. Never read a config file yourself; the layers (engine < project < user < runtime) do that
(ARCHITECTURE.md). The default in code must work with no config file at all.

## File formats

| Extension | What | Status |
|---|---|---|
| `.stokproj` | Project file, JSON (see decision 006) | implemented (Task 0.6) |
| `.scene` | Scene, JSON `{format:"stok.scene", version, entities[]}`, deterministic output (decision 028, `stok/scene/serialization.hpp`) | implemented (Task 4.5a) |
| `.prefab` | Prefab: the `.scene` format with exactly one root entity, instantiated with fresh GUIDs (`instantiatePrefabFromFile`) | implemented (Task 4.5b) |
| `<file>.meta` | Sidecar next to every source asset: JSON `{ metaVersion, guid, importer, settings }`; the GUID is the asset's identity (ARCHITECTURE "Assets") | implemented (Task 3.1) |
| `.stok` | Cooked asset: 64-byte header (magic, format / type / importer versions, GUID, payload size, source hash) + payload, `cache://cooked/<guid>.stok` (ARCHITECTURE "Assets"); model payload (type 1, type version 1): 64-byte payload header + vertices (48 B), indices, meshes, submeshes, LODs, instances, 16-byte aligned sections (`stok/asset/model_asset.hpp`) | implemented (Tasks 3.2, 3.3a) |
| `.stokpak` | Packed archive of cooked assets | done (Phase 12, decision 113) |
| `.slang` / `.spv` | Shader source (`shaders/`) / compiled SPIR-V, loaded as `engine://shaders/<name>.spv` | implemented (Tasks 0.3, 2.6, 2.7) |
| `.cfg` | cvar values, `name = value` per line (engine.cfg, project.cfg, user config) | implemented (Task 1.2) |

A change to any file format bumps the engine's minor version (`project(VERSION)` in the root CMakeLists.txt) and
updates the version in the repository's project files (decision 006).

## Adding a library

1. Ask first if it is a big or hard-to-replace dependency (CLAUDE.md rule 8); otherwise decide and write a
   decision note.
2. Add it to `vcpkg.json` (versions are pinned by the `builtin-baseline`), then re-run `cmake --preset dev`.
3. **Read the installed headers and the vcpkg "usage" output** (`build/dev/vcpkg_installed/x64-windows/include`,
   `share/<port>/`) before writing code against it. Do not write API calls from memory (rule 7).
4. Link it **PRIVATE** to the target that needs it; make it PUBLIC only if its types appear in a public header.
5. Add it to [THIRD_PARTY_NOTICES.md](../THIRD_PARTY_NOTICES.md) with its license **in the same change**.
6. Libraries only the cooker needs (importers, encoders) must not be linked into the player (roadmap, Phase 3).
7. Run `python tools/check_deps.py` and the full `ctest --preset dev`.

## Tests

- Unit tests use doctest in `tests/<module>/*_tests.cpp`; each test case becomes one ctest entry.
- Tests include public headers only (`check_deps.py` covers `tests/`).
- **Test case names must not contain square brackets `[ ]` or semicolons.** ctest discovers the doctest cases by listing
  their names into a generated CMake script, and those characters break it ("add_test called with incorrect number of
  arguments"); every test then fails. Write "between 0 and 1", not "[0, 1)".
- Tests create their files under the system temp folder (`stok_tests/...`), never in the repository.
- End-to-end tests drive the real player (`tests/player_smoke.py`). Rendering tests compare against golden
  images in `tests/golden/` with `stok_golden_compare` (see "Rendering and golden images" in ARCHITECTURE.md).
- A task is done when its acceptance commands have been run and their output pasted (CLAUDE.md rule 3).
