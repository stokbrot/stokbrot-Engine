find_package(doctest CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED) # tests parse the JSON files the engine writes

add_executable(stok_tests
    main.cpp
    support/alloc_counter.cpp
    core/assert_tests.cpp
    core/cvar_tests.cpp
    core/frame_stats_tests.cpp
    core/handle_tests.cpp
    core/log_tests.cpp
    core/memory_tests.cpp
    core/project_tests.cpp
    core/vfs_tests.cpp)
target_include_directories(stok_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(stok_tests PRIVATE stok::engine doctest::doctest nlohmann_json::nlohmann_json)
stok_target_defaults(stok_tests)

# one ctest entry per doctest test case
include(doctest)
doctest_discover_tests(stok_tests)

# a program that fails an assertion on purpose; the test checks how the failure looks
add_executable(stok_assert_demo assert_demo.cpp)
target_link_libraries(stok_assert_demo PRIVATE stok::engine)
stok_target_defaults(stok_assert_demo)
add_test(NAME assert_smoke
    COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/assert_smoke.py
            $<TARGET_FILE:stok_assert_demo> $<IF:$<CONFIG:Release>,off,on>)

# end-to-end: run the real player and check its exit codes and stats file
add_test(NAME player_smoke
    COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/player_smoke.py
            $<TARGET_FILE:stok_player>)
