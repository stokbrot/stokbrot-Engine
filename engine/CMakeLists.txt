find_package(nlohmann_json CONFIG REQUIRED)

add_library(stok_engine STATIC
    src/core/frame_stats.cpp
    src/core/input_script.cpp
    src/core/project.cpp
    src/core/version.cpp)
add_library(stok::engine ALIAS stok_engine)

# include/ is the ONLY public include directory; src/ stays private to the engine
target_include_directories(stok_engine
    PUBLIC  ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)

# JSON is an implementation detail: no public header includes nlohmann
target_link_libraries(stok_engine PRIVATE nlohmann_json::nlohmann_json)

target_compile_definitions(stok_engine PRIVATE
    STOK_VERSION_STRING="${PROJECT_VERSION}")

stok_target_defaults(stok_engine)
