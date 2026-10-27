# {{name}}

Engine version {{engineVersion}}. The game code is in `code/`; see `docs/SDK.md` of the SDK for the steps:

    cmake -S code -B code/build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=<sdk folder>
    cmake --build code/build

The module `{{ident}}.dll` lands next to `stok_player.exe` and `stok_editor.exe` in the SDK's `bin` folder.
