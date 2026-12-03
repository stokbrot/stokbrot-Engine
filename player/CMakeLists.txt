add_executable(stok_player
    src/audio_demo.cpp
    src/command_line.cpp
    src/fly_camera.cpp
    src/lightmap_bake_run.cpp
    src/main.cpp)
target_link_libraries(stok_player PRIVATE stok::engine)
add_dependencies(stok_player stok_shaders stok_engine_assets)
stok_target_defaults(stok_player)
stok_add_icon(stok_player "Stokbrot Player")
