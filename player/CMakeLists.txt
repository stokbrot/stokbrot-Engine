add_executable(stok_player src/main.cpp)
target_link_libraries(stok_player PRIVATE stok::engine)
add_dependencies(stok_player stok_shaders)
stok_target_defaults(stok_player)
