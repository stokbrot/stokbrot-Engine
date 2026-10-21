# The game's own components (Task 4.7): a static library that only uses the engine's public headers. Phase 8 loads it as the game module;
# for now the tests link it to prove a component defined outside the engine reaches saved scenes.
add_library(fps_game_components STATIC src/components.cpp)
target_include_directories(fps_game_components PUBLIC include)
target_link_libraries(fps_game_components PUBLIC stok::engine)
stok_target_defaults(fps_game_components)
