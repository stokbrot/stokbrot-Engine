add_library(stok_engine STATIC
    src/core/version.cpp)
add_library(stok::engine ALIAS stok_engine)

# include/ is the ONLY public include directory; src/ stays private to the engine
target_include_directories(stok_engine
    PUBLIC  ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)

target_compile_definitions(stok_engine PRIVATE
    STOK_VERSION_STRING="${PROJECT_VERSION}")

stok_target_defaults(stok_engine)
