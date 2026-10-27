# stok_add_game_module(<name> SOURCES a.cpp b.cpp ... [LIBRARIES libs...] [OUTPUT_DIRECTORY dir])
# A game module (decision 061): <name>.dll linked against stok::engine, written next to stok_player.exe / stok_editor.exe (the SDK's bin
# folder) unless OUTPUT_DIRECTORY says otherwise. The project file names it: "settings": { "gameModule": "<name>" }.
# Build it in Release with the same compiler as the engine; the engine refuses a module of another build flavour.
function(stok_add_game_module name)
    cmake_parse_arguments(ARG "" "OUTPUT_DIRECTORY" "SOURCES;LIBRARIES" ${ARGN})
    if(NOT ARG_SOURCES)
        message(FATAL_ERROR "stok_add_game_module(${name}): SOURCES is empty")
    endif()
    if(NOT ARG_OUTPUT_DIRECTORY)
        set(ARG_OUTPUT_DIRECTORY "${Stokbrot_BIN_DIR}")
    endif()
    add_library(${name} MODULE ${ARG_SOURCES})
    target_link_libraries(${name} PRIVATE stok::engine ${ARG_LIBRARIES})
    # STOK_COMPONENT (stok/game.hpp) names components "<module>.<Type>"
    target_compile_definitions(${name} PRIVATE STOK_MODULE_NAME="${name}")
    if(MSVC)
        target_compile_options(${name} PRIVATE /W4 /WX /permissive- /Zc:__cplusplus /utf-8 /wd4251 /wd4275)
        # the loaded copy looks for its .pdb next to itself (hot reload copies both), see projects/fps_game/code/CMakeLists.txt
        target_link_options(${name} PRIVATE /PDBALTPATH:%_PDB%)
    endif()
    set_target_properties(${name} PROPERTIES
        PREFIX ""
        LIBRARY_OUTPUT_DIRECTORY "${ARG_OUTPUT_DIRECTORY}"
        RUNTIME_OUTPUT_DIRECTORY "${ARG_OUTPUT_DIRECTORY}")
endfunction()
