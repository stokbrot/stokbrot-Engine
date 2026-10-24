# The game's own components (Task 4.7): a static library that only uses the engine's public headers. The tests link it directly to prove a
# component defined outside the engine reaches saved scenes; the game module below carries it into the player and the editor.
add_library(fps_game_components STATIC src/components.cpp src/data.cpp)
target_include_directories(fps_game_components PUBLIC include)
target_link_libraries(fps_game_components PUBLIC stok::engine)
stok_target_defaults(fps_game_components)

# The game module (Task 8.2, decision 061): fps_game.dll next to the executables; the project file names it (settings.gameModule).
add_library(fps_game MODULE src/module.cpp src/level.cpp src/hud.cpp src/menu.cpp src/weapon.cpp src/enemy.cpp src/objective.cpp)
target_link_libraries(fps_game PRIVATE fps_game_components stok::engine)
stok_target_defaults(fps_game)
# a module is a DLL on Windows but CMake files MODULE targets under the library directory: put it next to the executables
set_target_properties(fps_game PROPERTIES LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
# Hot reload (Task 8.3): the host loads a copy of the DLL. /PDBALTPATH:%_PDB% records only the .pdb's file name in the DLL, so a debugger looks
# next to the loaded copy (where the host also copies the .pdb) and never locks the build's .pdb, which the linker needs to overwrite.
if(MSVC)
    target_link_options(fps_game PRIVATE /PDBALTPATH:%_PDB%)
endif()
