add_executable(stok_cooker src/main.cpp)
target_link_libraries(stok_cooker PRIVATE stok::engine)
stok_target_defaults(stok_cooker)
