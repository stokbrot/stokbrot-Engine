add_executable(stok_editor src/main.cpp)
target_link_libraries(stok_editor PRIVATE stok::engine)
stok_target_defaults(stok_editor)
