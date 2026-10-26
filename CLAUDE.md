# Project: Stokbrot Engine — custom 3D engine (C++20, Vulkan 1.3, SDL3, EnTT, Jolt; game code in C++ modules, no scripting yet: decision 059)

## Ground rules
1. Work on ONE task at a time. Do not start work that is not in the current task.
2. Do not add features, abstractions or "improvements" beyond the acceptance criteria.
3. A task is done only when every acceptance command has been RUN and its output pasted
   into the task report. Never claim success from reading code.
4. Build and run after every meaningful change. Never leave main in a broken state.
5. Public API lives in engine/include/stok/. Editor, player, game modules and
   projects may include ONLY public headers.
6. Dependency direction: core -> platform -> gpu -> render -> asset; scene/physics/audio/anim/script
   depend on core only; `runtime` is the only glue that may include scene together with render/asset
   (decision 026). The renderer never includes scene/ECS headers. `game` (module host, decision 061) may include core, platform and scene.
7. Library versions are pinned in vcpkg.json. Before using a library API, read its header
   or docs in the installed version. Do not write API calls from memory.
8. Unsure about a design decision that is hard to reverse? Stop and ask. Otherwise decide,
   write a 3-line note in docs/decisions/NNN-title.md, and continue.
9. Every new system gets: Tracy zones, a debug name/log category, and a stats entry.
10. Keep docs/ARCHITECTURE.md and docs/CONVENTIONS.md current when you change structure.

## Conventions (full text in [docs/CONVENTIONS.md](docs/CONVENTIONS.md); structure in [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md); decision notes: [docs/decisions/000-template.md](docs/decisions/000-template.md))
Right-Handed, Y up, 1 unit = 1 meter. Reversed-Z, depth 0..1. Column-major matrices (GLM).
Color textures sRGB, data textures linear. Virtual paths only: engine:// project:// user:// cache://.

## Naming
| Where | Name |
|---|---|
| Project | Stokbrot Engine |
| C++ namespace | `stok::` |
| Public headers | `engine/include/stok/<module>/` → `#include "stok/core/version.hpp"` |
| Export macro | `STOK_API` (in `stok/core/export.hpp`) |
| CMake targets | `stok_engine` (alias `stok::engine`), `stok_editor`, `stok_player`, `stok_cooker` |
| Cooked assets / packed archive / project file | `.stok` / `.stokpak` / `.stokproj` |

Code style: types PascalCase, functions/methods camelCase, private members `camelCase_`,
constants UPPER_SNAKE, files snake_case. Format with `.clang-format`.

## Platform and build
Windows 11 + MSVC is the primary platform (see docs/ENVIRONMENT.md). The GPU is a real
RTX 3060 Ti; there is no software Vulkan device.

Run builds inside a VS 2022 developer shell ("Developer PowerShell for VS 2022", or
`vcvars64.bat`), which puts `cl`, `ninja` and the bundled `vcpkg` (`VCPKG_ROOT`) on PATH.

```
cmake --preset dev   && cmake --build --preset dev      # daily build (RelWithDebInfo)
cmake --preset debug && cmake --build --preset debug    # no optimization + AddressSanitizer
cmake --preset release && cmake --build --preset release
build\dev\bin\stok_player.exe                           # all exes land in build/<preset>/bin
```

Tests: `ctest --preset dev` runs everything (unit tests, `player_smoke`, `check_deps`); `ctest --preset dev -L fast` skips the full-size stress runs
(doctest cases named `... (slow)` in suite `slow`, label `slow`; `ctest -L slow` runs only those). Architecture guardrails alone:
`cmake --build --preset dev --target check_deps` fails on forbidden #includes; run it after touching includes or adding a module (table in tools/check_deps.py).

Own targets call `stok_target_defaults(<target>)` (cmake/StokTargetDefaults.cmake): /W4 /WX,
/permissive-, /Zc:__cplusplus, /utf-8, optional ASan. Never apply it to third-party code.

## Verification tools you must use (built in Task 0.5)
- `build\dev\bin\stok_player.exe --headless --frames N --stats out.json` (`--screenshot out.png` saves the last frame; set `--set render.width=64 --set render.height=48 --set "render.clear_color=0.5 0.25 0 1"`)
- `--input-script file.json --input-trace out.json` plays scripted input and records every frame's input state (replaces real devices)
- `--fixed-dt SECONDS` makes a run deterministic (N frames give exactly floor(N*dt*tickRate) ticks); `--headless` = SDL dummy video driver
- `--project projects/sandbox` to open a project; exit codes and the stats schema are in docs/ARCHITECTURE.md
- `ctest --preset dev` for unit tests; golden-image tests in tests/golden/ (`build\dev\bin\stok_golden_compare actual.png expected.png [--tolerance N] [--diff d.png]`)
- Vulkan validation must report ZERO errors in every run

## Where the project stands (read this first in a new session)
Phases 0 to 4 are done (core, platform, input, Vulkan renderer, asset pipeline: cooker, materials, async asset manager, hot reload, Sponza,
a player-only fly camera, and Phase 4: EnTT world with stages, transforms/hierarchy, render list + `runtime` module, reflection, `.scene` files, prefabs,
event bus, game-defined components).
Phases 5 (lighting, materials, render graph), 6 (editor) and 7 (gameplay foundations: input actions, debug draw, Jolt physics, character
controller, camera rig, animation and GPU skinning, audio, navigation, crowd) are done. Open 🧑 checks are in docs/HUMAN_CHECKS.md (7a/7b feel and
listening, the Phase 6 editor gate). Phase 8 (decision 059, no Lua) is done: the engine is a DLL, game code is a hot-reloadable C++ module
(`stok/game/game_module.hpp`), data files in `project://data` reload on change (`DataStore`, decision 064), and fps_game uses only the gameplay
façade (`stok/game/gameplay.hpp`, decision 065; check_deps enforces it). Known gap: the player does not connect physics or audio to the façade yet.
Phase 11 (advanced visuals behind cvars and the quality presets low/medium/high/ultra: TAA, FSR 1 render scale, clustered lights, decals, GPU particles,
GTAO, reflection probes, SSR, GPU-baked lightmaps, volumetric fog; Graphics block in the settings menu) is done; its report with the frame-time table is in docs/TASKS.md, the
visual-quality gate is in docs/HUMAN_CHECKS.md (11). Next: see docs/TASKS.md Phase 12.
The phase reports, deviations and open issues are at the end of Phase 1, 3 and 4 in @docs/TASKS.md; how things work is in docs/ARCHITECTURE.md; by-hand checks are in docs/HUMAN_CHECKS.md.
Gotchas that cost time before:
- Tests never open windows: the player runs headless and with its own `--user-dir` (see `run()` in tests/player_smoke.py). Never read or write
  the real `%APPDATA%\Stokbrot` in a test.
- doctest case names must NOT contain `[ ]` or `;` (breaks ctest discovery for the whole suite). `STOK_ASSERT/VERIFY/LOG` need a format string.
- Tracy is ON only in `dev` (OFF in `debug` and `release`); one `STOK_PROFILE_ZONE` per scope. No ThreadSanitizer/UBSan with MSVC (ASan only).
- Do not edit docs with PowerShell `Get-Content`/`Set-Content` (it corrupts non-ASCII text); use the Edit tool. IDE IntelliSense errors are
  often false (it ignores the CMake settings): trust the compiler.
- A full `ctest` per preset takes minutes (one process per test case): run all three presets in the background, and repeat flaky-looking
  tests many times before calling them fixed (several real bugs here showed up only 1 run in 5).
- cvar names are lowercase dot-separated; new tunables are cvars; new systems need a log category, a stats entry and a Tracy zone (rule 9).

## Report format at the end of each task
- What changed (files)
- Acceptance commands run + real output
- Screenshots produced (paths)
- Known issues / things a human must check

## Tasks
The task list lives in @docs/TASKS.md. Task template and agent pitfalls: docs/agent_task_pack.md.

<!-- TODO(you): add the "scripts command, they don't compute" rule here -->
