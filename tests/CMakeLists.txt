find_package(doctest CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED) # tests parse the JSON files the engine writes

add_executable(stok_tests
    main.cpp
    core/frame_stats_tests.cpp
    core/project_tests.cpp)
target_link_libraries(stok_tests PRIVATE stok::engine doctest::doctest nlohmann_json::nlohmann_json)
stok_target_defaults(stok_tests)

# one ctest entry per doctest test case
include(doctest)
doctest_discover_tests(stok_tests)

# end-to-end: run the real player and check its exit codes and stats file
add_test(NAME player_smoke
    COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/player_smoke.py
            $<TARGET_FILE:stok_player>)
