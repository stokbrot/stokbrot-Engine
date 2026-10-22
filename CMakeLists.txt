cmake_minimum_required(VERSION 3.24)
project(stokbrot VERSION 0.2.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# all executables and DLLs land in one folder per preset: build/<preset>/bin
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

option(STOK_ASAN "Build own targets with AddressSanitizer" OFF)
option(STOK_TRACY "Link the Tracy profiler client (STOK_PROFILE_ZONE becomes real)" ON)
option(STOK_SHARED_ENGINE "Build stok_engine as a shared library (game modules need one copy of the engine state)" ON)
option(STOK_COUNT_ALLOCATIONS "The engine replaces operator new to count allocations per thread (tests: zero-allocation checks of engine code)" ON)
option(STOK_BUILD_SAMPLES "Build samples/ (hello_triangle)" ON)

include(cmake/StokTargetDefaults.cmake)
include(cmake/StokShaders.cmake)

# engine_assets/ next to the executables (build/<preset>/bin/engine_assets); the player mounts it as engine://
add_custom_target(stok_engine_assets ALL
    COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_SOURCE_DIR}/engine_assets ${CMAKE_BINARY_DIR}/bin/engine_assets
    COMMENT "Copying engine_assets")

# templates/ next to the executables (build/<preset>/bin/templates); the editor creates projects from them (Task 6.1)
add_custom_target(stok_templates ALL
    COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_SOURCE_DIR}/templates ${CMAKE_BINARY_DIR}/bin/templates
    COMMENT "Copying templates")

# architecture guardrails (tools/check_deps.py): `cmake --build <dir> --target check_deps` or ctest
find_package(Python3 REQUIRED COMPONENTS Interpreter)
enable_testing()
set(STOK_CHECK_DEPS ${Python3_EXECUTABLE} -I ${CMAKE_SOURCE_DIR}/tools/check_deps.py)
add_custom_target(check_deps
    COMMAND ${STOK_CHECK_DEPS} --root ${CMAKE_SOURCE_DIR}
    COMMENT "Checking dependency direction and public/private headers"
    VERBATIM)
add_test(NAME check_deps COMMAND ${STOK_CHECK_DEPS} --root ${CMAKE_SOURCE_DIR})
add_test(NAME check_deps_self_test COMMAND ${STOK_CHECK_DEPS} --self-test)
set_tests_properties(check_deps check_deps_self_test PROPERTIES LABELS fast)

add_subdirectory(engine)
add_subdirectory(projects/fps_game/code)
add_subdirectory(editor)
add_subdirectory(player)
add_subdirectory(cooker)
add_subdirectory(tests)

if(STOK_BUILD_SAMPLES)
    add_subdirectory(samples/hello_triangle)
endif()
