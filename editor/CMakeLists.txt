add_executable(stok_editor src/main.cpp)
target_link_libraries(stok_editor PRIVATE stok::engine)
add_dependencies(stok_editor stok_shaders)
stok_target_defaults(stok_editor)
