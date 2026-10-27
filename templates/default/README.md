# {{name}}

Engine version {{engineVersion}}. The game code is in `code/`; see `docs/SDK.md` of the SDK for the steps:

    cmake -S code -B code/build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=<sdk folder>
    cmake --build code/build

The module `{{ident}}.dll` lands next to `stok_player.exe` and `stok_editor.exe` in the SDK's `bin` folder.

In the editor you do not need these commands: saving a file in `code/src/` rebuilds and reloads the module (cvar `editor.code.auto_build`). Code is written with `#include "stok/game.hpp"`; see `docs/TUTORIAL_CODE_FROM_SCRATCH.md`.
