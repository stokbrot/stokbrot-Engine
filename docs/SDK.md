# Stokbrot SDK

For making a game with C++ code without building the engine. Windows 11, MSVC (Visual Studio 2022), CMake 3.24 or newer, Ninja. Release builds only.

## Get the SDK

From the engine repository (in a VS 2022 developer shell):

    cmake --preset release
    cmake --build --preset release
    cmake --install build/release --prefix C:\stokbrot-sdk

The SDK folder holds `bin\` (stok_editor.exe, stok_player.exe, stok_cooker.exe, the DLLs, engine_assets, templates), `include\`, `lib\` and `lib\cmake\Stokbrot`. The MSVC runtime DLLs (about 1.4 MB) are installed into `bin\` too, so the folder runs on a PC without Visual Studio. Use an **x64** shell: a 32-bit shell builds a 32-bit engine.

## Make a project with code

    C:\stokbrot-sdk\bin\stok_editor.exe --new-project MyGame --dir C:\games

(or File > New Project in the editor). Every project has code: the folder holds `MyGame.stokproj` (with `settings.gameModule` = `MyGame`), `scenes/`, and `code/` with a CMakeLists.txt and an empty `src/module.cpp`. Add behaviour with **Code > New Component...** in the editor; it writes `code/src/<Name>.cpp` and builds on save.

## Build the module

    cd C:\games\MyGame
    cmake -S code -B code\build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=C:\stokbrot-sdk
    cmake --build code\build

`stok_add_game_module(MyGame SOURCES ...)` writes `MyGame.dll` into `C:\stokbrot-sdk\bin`, next to the player and editor. Use the same compiler as the engine was built with; the engine refuses a module of another build flavour (debug vs release).

## Run it

    C:\stokbrot-sdk\bin\stok_player.exe --project C:\games\MyGame

Or open the project in `stok_editor.exe`. The module's components show in the inspector; its systems run in Play. In the editor the code rebuilds when you save a file under `code/src/`.

## Write game code

One header, `#include "stok/game.hpp"`, is enough. A component is a struct with optional hooks (`start`, `earlyUpdate`, `update`, `frame`, `event`) and one `STOK_COMPONENT` line that lists its fields (decision 117):

    #include "stok/game.hpp"

    struct Spin {
        float degreesPerSecond = 90.0f;
        void update(game::Entity self, float dt) { self.rotateY(degreesPerSecond * dt); }
    };
    STOK_COMPONENT(Spin, degreesPerSecond)

The tutorial `TUTORIAL_CODE_FROM_SCRATCH.md` builds a counter, a spinner, a bobber, a door and a button this way. Systems written with `stok::ModulePart` stay available for logic across entities.

## Ship it

    C:\stokbrot-sdk\bin\stok_cooker.exe export --project C:\games\MyGame --out C:\ship\MyGame --zip

See ARCHITECTURE.md (Folder export) for what the folder holds.
