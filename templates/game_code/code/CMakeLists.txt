# The game module of {{name}}: {{ident}}.dll, loaded by stok_player.exe and stok_editor.exe (settings.gameModule in the project file).
# Configure against the SDK:  cmake -S code -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=<sdk folder>
cmake_minimum_required(VERSION 3.24)
project({{ident}} LANGUAGES CXX)

find_package(Stokbrot REQUIRED)

stok_add_game_module({{ident}} SOURCES src/module.cpp)
