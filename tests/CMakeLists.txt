find_package(doctest CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED) # tests parse the JSON files the engine writes
find_package(SDL3 CONFIG REQUIRED)          # window tests push synthetic SDL events

add_executable(stok_tests
    main.cpp
    support/alloc_counter.cpp
    core/assert_tests.cpp
    core/cvar_tests.cpp
    core/frame_clock_tests.cpp
    core/frame_stats_tests.cpp
    core/handle_tests.cpp
    core/image_tests.cpp
    core/input_script_tests.cpp
    core/input_tests.cpp
    core/input_trace_tests.cpp
    core/jobs_tests.cpp
    core/log_tests.cpp
    core/memory_tests.cpp
    core/project_tests.cpp
    core/vfs_tests.cpp
    core/window_input_tests.cpp
    core/window_tests.cpp
    gpu/gpu_device_tests.cpp
    gpu/gpu_frame_tests.cpp
    gpu/gpu_resource_tests.cpp
    gpu/gpu_swapchain_tests.cpp
    render/camera_tests.cpp
    render/depth_tests.cpp
    render/texture_tests.cpp
    render/pass_timing_tests.cpp
    render/mesh_tests.cpp
    render/pipeline_tests.cpp
    render/renderer_tests.cpp
    render/ui_tests.cpp)
target_include_directories(stok_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(stok_tests PRIVATE stok::engine doctest::doctest nlohmann_json::nlohmann_json SDL3::SDL3)
stok_target_defaults(stok_tests)
# the engine shaders and assets the renderer tests load through engine://
target_compile_definitions(stok_tests PRIVATE STOK_TEST_ENGINE_ASSETS="${CMAKE_BINARY_DIR}/bin/engine_assets")
add_dependencies(stok_tests stok_shaders stok_engine_assets)

# one ctest entry per doctest test case
include(doctest)
# Full-size stress runs are named "... (slow)" and declared with `* doctest::test_suite("slow")`
# (`stok_tests -ts=slow` runs just those); label_fast_tests.cmake labels them "slow" and every other case "fast".
# `ctest -L fast` skips the slow ones, `ctest -L slow` runs only them, plain `ctest` runs both.
# A hang (a deadlock in a job test, say) must fail the test, not stall the run.
doctest_discover_tests(stok_tests PROPERTIES TIMEOUT 300)
set_property(DIRECTORY APPEND PROPERTY TEST_INCLUDE_FILES ${CMAKE_CURRENT_SOURCE_DIR}/label_fast_tests.cmake)

# a program that fails an assertion on purpose; the test checks how the failure looks
add_executable(stok_assert_demo assert_demo.cpp)
target_link_libraries(stok_assert_demo PRIVATE stok::engine)
stok_target_defaults(stok_assert_demo)
add_test(NAME assert_smoke
    COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/assert_smoke.py
            $<TARGET_FILE:stok_assert_demo> $<IF:$<CONFIG:Release>,off,on>)
set_tests_properties(assert_smoke PROPERTIES LABELS fast)

# job system benchmark: a real run is manual (`stok_jobs_benchmark`), ctest runs a quick correctness pass
add_executable(stok_jobs_benchmark jobs_benchmark.cpp)
target_link_libraries(stok_jobs_benchmark PRIVATE stok::engine)
stok_target_defaults(stok_jobs_benchmark)
add_test(NAME jobs_benchmark_quick COMMAND stok_jobs_benchmark --quick)
set_tests_properties(jobs_benchmark_quick PROPERTIES TIMEOUT 120 PASS_REGULAR_EXPRESSION "all results match the plain loop" LABELS fast)

# end-to-end: run the real player and check its exit codes and stats file
add_test(NAME player_smoke
    COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/player_smoke.py
            $<TARGET_FILE:stok_player>)
set_tests_properties(player_smoke PROPERTIES LABELS fast)

# golden images: the compare tool, and an end-to-end check (player --screenshot -> compare tool -> committed golden)
add_executable(stok_golden_compare golden/golden_compare.cpp)
target_link_libraries(stok_golden_compare PRIVATE stok::engine)
stok_target_defaults(stok_golden_compare)
add_test(NAME golden_clear_color
    COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/golden/golden_check.py
            $<TARGET_FILE:stok_player> $<TARGET_FILE:stok_golden_compare> ${CMAKE_CURRENT_SOURCE_DIR}/golden)
set_tests_properties(golden_clear_color PROPERTIES LABELS fast TIMEOUT 120)
