find_package(fastgltf CONFIG REQUIRED)
find_package(meshoptimizer CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)
find_package(directxtex CONFIG REQUIRED)
find_package(xatlas CONFIG REQUIRED)
find_path(STB_INCLUDE_DIR stb_image.h REQUIRED)

# The importers and the cook step as a static library, so the cooker and the tests use the same code.
# Importer libraries (fastgltf, meshoptimizer, xatlas, DirectXTex) are linked HERE and nowhere else: neither stok_engine
# nor stok_player may link them (decision 023; the ctest `importer_link_check` enforces it).
add_library(stok_importers STATIC
    src/cook.cpp
    src/cooker_log.cpp
    src/importers/material_importer.cpp
    src/importers/model_importer.cpp
    src/importers/texture_importer.cpp)
target_include_directories(stok_importers PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_include_directories(stok_importers PRIVATE ${STB_INCLUDE_DIR})
target_link_libraries(stok_importers PUBLIC stok::engine
    PRIVATE fastgltf::fastgltf meshoptimizer::meshoptimizer xatlas::xatlas nlohmann_json::nlohmann_json Microsoft::DirectXTex)
stok_target_defaults(stok_importers)

add_executable(stok_cooker src/main.cpp src/export.cpp)
target_link_libraries(stok_cooker PRIVATE stok_importers nlohmann_json::nlohmann_json)
stok_target_defaults(stok_cooker)
