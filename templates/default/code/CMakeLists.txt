# The game module of {{name}}: {{ident}}.dll, loaded by stok_player.exe and stok_editor.exe (settings.gameModule in the project file).
# The editor builds it (Code > Build Code, Ctrl+B). By hand:  cmake -S code -B code/build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=<sdk folder>
cmake_minimum_required(VERSION 3.24)
project({{ident}} LANGUAGES CXX)

find_package(Stokbrot REQUIRED)

# every .cpp in src/ is part of the module; a new file is picked up by the next build without touching this file
file(GLOB MODULE_SOURCES CONFIGURE_DEPENDS src/*.cpp)
stok_add_game_module({{ident}} SOURCES ${MODULE_SOURCES})
