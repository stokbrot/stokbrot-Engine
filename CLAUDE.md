# Project: Stokbrot Engine — custom 3D engine (C++20, Vulkan 1.3, SDL3, EnTT, Jolt, LuaJIT)

## Ground rules
1. Work on ONE task at a time. Do not start work that is not in the current task.
2. Do not add features, abstractions or "improvements" beyond the acceptance criteria.
3. A task is done only when every acceptance command has been RUN and its output pasted
   into the task report. Never claim success from reading code.
4. Build and run after every meaningful change. Never leave main in a broken state.
5. Public API lives in engine/include/stok/. Editor, player, game modules and
   projects may include ONLY public headers.
6. Dependency direction: core -> platform -> gpu -> render; scene/physics/audio/anim/script
   depend on core only. The renderer never includes scene/ECS headers.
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

Tests: `ctest --preset dev` runs everything (unit tests, `player_smoke`, `check_deps`). Architecture guardrails alone:
`cmake --build --preset dev --target check_deps` fails on forbidden #includes; run it after touching includes or adding a module (table in tools/check_deps.py).

Own targets call `stok_target_defaults(<target>)` (cmake/StokTargetDefaults.cmake): /W4 /WX,
/permissive-, /Zc:__cplusplus, /utf-8, optional ASan. Never apply it to third-party code.

## Verification tools you must use (built in Task 0.5)
- `build\dev\bin\stok_player.exe --headless --frames N --stats out.json` (`--screenshot` exits 4 until Task 2.4)
- `--input-script file.json` for scripted input (validated now, executed from Task 1.8)
- `--project projects/sandbox` to open a project; exit codes and the stats schema are in docs/ARCHITECTURE.md
- `ctest --preset dev` for unit tests; golden-image tests in tests/golden/ (from Task 2.4)
- Vulkan validation must report ZERO errors in every run

## Report format at the end of each task
- What changed (files)
- Acceptance commands run + real output
- Screenshots produced (paths)
- Known issues / things a human must check

## Tasks
The task list lives in @docs/TASKS.md. Task template and agent pitfalls: docs/agent_task_pack.md.

<!-- TODO(you): add the "scripts command, they don't compute" rule here -->
