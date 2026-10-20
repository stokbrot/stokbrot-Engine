add_executable(stok_player src/main.cpp)
target_link_libraries(stok_player PRIVATE stok::engine)
stok_target_defaults(stok_player)
