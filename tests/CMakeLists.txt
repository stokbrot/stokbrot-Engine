find_package(doctest CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED) # tests parse the JSON files the engine writes
find_package(SDL3 CONFIG REQUIRED)          # window tests push synthetic SDL events

# a second DLL against the public headers only, standing in for a game module (Task 8.1, decision 060)
if(STOK_SHARED_ENGINE)
    add_library(stok_probe_module SHARED shared_engine/probe_module.cpp)
    target_include_directories(stok_probe_module PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
    target_compile_definitions(stok_probe_module PRIVATE PROBE_MODULE_BUILD=1)
    target_link_libraries(stok_probe_module PUBLIC stok::engine)
    stok_target_defaults(stok_probe_module)
    # two builds of one module, "before and after an edit", for the hot reload tests (Task 8.3); kept out of bin/ so nothing loads them by accident
    foreach(variant 1 2)
        add_library(stok_reload_module_v${variant} MODULE game/reload_module.cpp)
        target_compile_definitions(stok_reload_module_v${variant} PRIVATE RELOAD_VARIANT=${variant})
        target_link_libraries(stok_reload_module_v${variant} PRIVATE stok::engine)
        stok_target_defaults(stok_reload_module_v${variant})
        set_target_properties(stok_reload_module_v${variant} PROPERTIES LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/test_modules
                              RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/test_modules)
    endforeach()
    # a module with a data struct and a system that follows its data file, for the data reload smoke test (Task 8.5)
    add_library(stok_data_probe_module MODULE game/data_probe_module.cpp)
    target_link_libraries(stok_data_probe_module PRIVATE stok::engine)
    stok_target_defaults(stok_data_probe_module)
    set_target_properties(stok_data_probe_module PROPERTIES LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/test_modules
                          RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/test_modules)
    # decision 121: ticks, then asks for another level, saves, switches back and loads the save from the other level
    add_library(stok_level_probe_module MODULE game/level_probe_module.cpp)
    target_link_libraries(stok_level_probe_module PRIVATE stok::engine)
    stok_target_defaults(stok_level_probe_module)
    set_target_properties(stok_level_probe_module PROPERTIES LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/test_modules
                          RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/test_modules)
endif()

add_executable(stok_tests
    main.cpp
    support/alloc_counter.cpp
    asset/asset_database_tests.cpp
    asset/asset_manager_tests.cpp
    asset/cooked_asset_tests.cpp
    core/event_bus_tests.cpp
    core/localization_tests.cpp
    core/guid_tests.cpp
    asset/material_tests.cpp
    asset/model_importer_tests.cpp
    asset/texture_importer_tests.cpp
    core/assert_tests.cpp
    core/cvar_tests.cpp
    core/frame_clock_tests.cpp
    core/frame_stats_tests.cpp
    core/perf_recorder_tests.cpp
    anim/animation_tests.cpp
    anim/blend_space_tests.cpp
    anim/root_motion_tests.cpp
    anim/ik_tests.cpp
    audio/audio_mixer_tests.cpp
    audio/audio_effects_tests.cpp
    nav/nav_crowd_tests.cpp
    nav/nav_mesh_tests.cpp
    core/camera_rig_tests.cpp
    core/debug_draw_tests.cpp
    core/handle_tests.cpp
    core/pak_tests.cpp
    core/image_tests.cpp
    core/input_actions_tests.cpp
    core/input_script_tests.cpp
    physics/character_tests.cpp
    physics/physics_world_tests.cpp
    physics/ragdoll_tests.cpp
    core/input_tests.cpp
    core/input_trace_tests.cpp
    core/jobs_tests.cpp
    core/log_tests.cpp
    core/memory_tests.cpp
    core/project_tests.cpp
    core/vfs_tests.cpp
    core/window_input_tests.cpp
    core/window_tests.cpp
    gpu/gpu_compute_tests.cpp
    gpu/gpu_device_tests.cpp
    gpu/gpu_frame_tests.cpp
    gpu/gpu_resource_tests.cpp
    gpu/gpu_swapchain_tests.cpp
    render/camera_tests.cpp
    render/lightmap_pack_tests.cpp
    render/quality_tests.cpp
    render/render_graph_tests.cpp
    render/shadow_atlas_tests.cpp
    render/shadow_cascade_tests.cpp
    render/shadow_tests.cpp
    render/depth_tests.cpp
    render/texture_tests.cpp
    render/pass_timing_tests.cpp
    render/debug_lines_tests.cpp
    render/mesh_tests.cpp
    render/pick_tests.cpp
    render/material_tests.cpp
    render/pbr_tests.cpp
    render/environment_tests.cpp
    render/post_tests.cpp
    render/grading_tests.cpp
    render/owner_tests.cpp
    render/skinning_tests.cpp
    render/gpu_scene_tests.cpp
    render/prepass_tests.cpp
    render/motion_tests.cpp
    render/taa_tests.cpp
    render/fsr_tests.cpp
    render/cluster_tests.cpp
    render/decal_tests.cpp
    render/gtao_tests.cpp
    render/fog_tests.cpp
    render/probe_tests.cpp
    render/ssr_tests.cpp
    render/particle_tests.cpp
    render/pipeline_tests.cpp
    runtime/runtime_tests.cpp
    runtime/animation_runtime_tests.cpp
    runtime/audio_runtime_tests.cpp
    runtime/ui_runtime_tests.cpp
    runtime/save_game_tests.cpp
    scene/reflection_tests.cpp
    scene/serialization_tests.cpp
    scene/prefab_tests.cpp
    scene/transform_tests.cpp
    scene/game_component_tests.cpp
    scene/data_reflection_tests.cpp
    scene/world_tests.cpp
    render/renderer_tests.cpp
    render/ui_tests.cpp
    editor/editor_camera_tests.cpp
    editor/primitives_tests.cpp
    editor/scene_editing_tests.cpp
    editor/gizmo_tests.cpp
    editor/file_ops_tests.cpp
    editor/code_tools_tests.cpp
    editor/project_templates_tests.cpp
    editor/ui_documents_tests.cpp
    ../editor/src/project_templates.cpp
    ../editor/src/ui_documents.cpp
    editor/input_config_tests.cpp
    ../editor/src/file_ops.cpp
    ../editor/src/code_tools.cpp
    ../editor/src/input_config.cpp
    editor/asset_filter_tests.cpp
    editor/console_filter_tests.cpp
    ../editor/src/editor_camera.cpp
    ../editor/src/scene_editing.cpp
    ../editor/src/primitives.cpp
    ../editor/src/gizmo.cpp
    ../editor/src/asset_filter.cpp
    ../editor/src/console_filter.cpp) # Task 6.2: the editor's camera is plain math over the public input API
target_include_directories(stok_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_SOURCE_DIR}/editor/src)
target_link_libraries(stok_tests PRIVATE stok::engine fps_game_components stok_importers doctest::doctest nlohmann_json::nlohmann_json SDL3::SDL3)
stok_target_defaults(stok_tests)
target_sources(stok_tests PRIVATE game/gameplay_tests.cpp game/behaviour_tests.cpp)
if(STOK_SHARED_ENGINE)
    target_sources(stok_tests PRIVATE core/shared_engine_tests.cpp)
    target_link_libraries(stok_tests PRIVATE stok_probe_module)
    # game modules (Task 8.2): the real fps_game module and a DLL that is no module
    target_sources(stok_tests PRIVATE game/game_module_tests.cpp game/data_store_tests.cpp)
    add_dependencies(stok_tests fps_game stok_reload_module_v1 stok_reload_module_v2)
    target_compile_definitions(stok_tests PRIVATE STOK_TEST_FPS_GAME_MODULE="$<TARGET_FILE:fps_game>"
                                                  STOK_TEST_NOT_A_MODULE="$<TARGET_FILE:stok_probe_module>"
                                                  STOK_TEST_RELOAD_V1="$<TARGET_FILE:stok_reload_module_v1>"
                                                  STOK_TEST_RELOAD_V2="$<TARGET_FILE:stok_reload_module_v2>"
                                                  STOK_TEST_FPS_GAME_PROJECT="${CMAKE_SOURCE_DIR}/projects/fps_game")
endif()
# the committed glTF test models (tools/make_test_models.py) the importer tests read
target_compile_definitions(stok_tests PRIVATE STOK_TEST_TEMPLATES_DIR="${CMAKE_SOURCE_DIR}/templates")
target_compile_definitions(stok_tests PRIVATE STOK_TEST_ASSETS_DIR="${CMAKE_SOURCE_DIR}/test_assets")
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

# Task 10.0: the perf harness: a short --benchmark run, the bench file, the perf.* stats keys and tools/perf_compare.py (keys only, no timing asserts)
add_test(NAME perf_smoke
    COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/perf_smoke.py $<TARGET_FILE:stok_player> ${CMAKE_SOURCE_DIR}/tools/perf_compare.py)
set_tests_properties(perf_smoke PROPERTIES LABELS fast TIMEOUT 300)

# end-to-end: the player opens the project's game module (Task 8.2); a missing module or a library that is none is refused and the run goes on
if(STOK_SHARED_ENGINE)
    add_test(NAME game_module_smoke
        COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/game_module_smoke.py
                $<TARGET_FILE:stok_player> $<TARGET_FILE:fps_game> $<TARGET_FILE:stok_probe_module>)
    set_tests_properties(game_module_smoke PROPERTIES LABELS fast TIMEOUT 120)
    add_test(NAME game_module_reload_smoke
        COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/game_module_reload_smoke.py
                $<TARGET_FILE:stok_player> $<TARGET_FILE:stok_reload_module_v1> $<TARGET_FILE:stok_reload_module_v2> $<TARGET_FILE:stok_probe_module>)
    set_tests_properties(game_module_reload_smoke PROPERTIES LABELS fast TIMEOUT 180)
    add_test(NAME data_reload_smoke
        COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/data_reload_smoke.py
                $<TARGET_FILE:stok_player> $<TARGET_FILE:stok_data_probe_module>)
    set_tests_properties(data_reload_smoke PROPERTIES LABELS fast TIMEOUT 180)
    # decision 121: game::loadLevel destroys and reloads, progress carries over, a save loads across levels
    add_test(NAME level_switch_scenario
        COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/level_switch_scenario.py
                $<TARGET_FILE:stok_player> $<TARGET_FILE:stok_level_probe_module>)
    set_tests_properties(level_switch_scenario PROPERTIES LABELS fast TIMEOUT 180)
    # Task 8.6: the door and the alarm of fps_game, from the module plus project://data/alarm.json, deterministic with --fixed-dt
    add_test(NAME door_alarm_scenario
        COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/door_alarm_scenario.py
                $<TARGET_FILE:stok_player> $<TARGET_FILE:fps_game> ${CMAKE_SOURCE_DIR}/projects/fps_game)
    set_tests_properties(door_alarm_scenario PROPERTIES LABELS fast TIMEOUT 180)
    # Door tutorial: the Button component (Interact -> event on the target, popup, sound), the eased door
    add_test(NAME button_scenario
        COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/button_scenario.py
                $<TARGET_FILE:stok_player> $<TARGET_FILE:fps_game> ${CMAKE_SOURCE_DIR}/projects/fps_game)
    set_tests_properties(button_scenario PROPERTIES LABELS fast TIMEOUT 180)
    # Task 9.7: a checkpoint saves, a new process loads it; version 0 migrates; corrupt and newer files are refused
    add_test(NAME save_scenario
        COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/save_scenario.py
                $<TARGET_FILE:stok_player> $<TARGET_FILE:fps_game> ${CMAKE_SOURCE_DIR}/projects/fps_game)
    set_tests_properties(save_scenario PROPERTIES LABELS fast TIMEOUT 240)
    # Task 9.8: the weapon fires at a dummy: hits, damage, ammo, reload, recoil recovery, impact sounds by surface
    add_test(NAME weapon_scenario
        COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/weapon_scenario.py
                $<TARGET_FILE:stok_player> $<TARGET_FILE:fps_game> ${CMAKE_SOURCE_DIR}/projects/fps_game)
    set_tests_properties(weapon_scenario PROPERTIES LABELS fast TIMEOUT 300)
    # Task 9.9: enemies patrol, perceive (sight, hearing), chase around a wall, shoot back, take cover and die
    add_test(NAME enemy_scenario
        COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/enemy_scenario.py
                $<TARGET_FILE:stok_player> $<TARGET_FILE:fps_game> ${CMAKE_SOURCE_DIR}/projects/fps_game)
    set_tests_properties(enemy_scenario PROPERTIES LABELS fast TIMEOUT 600)
    # Task 9.10: the level from the main menu to the end screen by scripted input (no god mode), then death and Retry from the checkpoint
    add_test(NAME level_scenario
        COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/level_scenario.py
                $<TARGET_FILE:stok_player> $<TARGET_FILE:stok_cooker> $<TARGET_FILE:fps_game> ${CMAKE_SOURCE_DIR}/projects/fps_game)
    set_tests_properties(level_scenario PROPERTIES LABELS fast TIMEOUT 900)
    # Task 12.1b: the same playthrough with only a .stokpak left (no scenes, ui, data, cooked assets or engine_assets on disk)
    add_test(NAME pak_scenario
        COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/pak_scenario.py
                $<TARGET_FILE:stok_player> $<TARGET_FILE:stok_cooker> $<TARGET_FILE:fps_game> ${CMAKE_SOURCE_DIR}/projects/fps_game)
    set_tests_properties(pak_scenario PROPERTIES LABELS fast TIMEOUT 900)
    # Task 12.3: every --crash-test kind leaves a minidump + log tail in user://crashes; the dump symbolizes; a missing GPU exits 4
    add_test(NAME crash_scenario
        COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/crash_scenario.py $<TARGET_FILE:stok_player> ${CMAKE_SOURCE_DIR})
    set_tests_properties(crash_scenario PROPERTIES LABELS fast TIMEOUT 600)
    # Task 9.11: stok_cooker export into a temp folder; the exported player starts without arguments from another folder and plays the level
    add_test(NAME export_scenario
        COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/export_scenario.py
                $<TARGET_FILE:stok_player> $<TARGET_FILE:stok_cooker> $<TARGET_FILE:fps_game> ${CMAKE_SOURCE_DIR}/projects/fps_game)
    set_tests_properties(export_scenario PROPERTIES LABELS fast TIMEOUT 900)
    # Task 9.6: a scripted mouse clicks through the menus, changes sensitivity and a binding, quits; a second run reads them back
    add_test(NAME menu_scenario
        COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/menu_scenario.py
                $<TARGET_FILE:stok_player> ${CMAKE_SOURCE_DIR}/projects/fps_game ${CMAKE_BINARY_DIR}/menu_work)
    set_tests_properties(menu_scenario PROPERTIES LABELS fast TIMEOUT 180)
    # Task 9.4: an Animator component plays a skinned model, its clip events reach the game module
    add_test(NAME anim_events_scenario
        COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/anim_events_scenario.py
                $<TARGET_FILE:stok_player> $<TARGET_FILE:stok_cooker> $<TARGET_FILE:fps_game> ${CMAKE_SOURCE_DIR}/projects/fps_game
                ${CMAKE_SOURCE_DIR}/test_assets)
    set_tests_properties(anim_events_scenario PROPERTIES LABELS fast TIMEOUT 300)
    # Task 13.4: a dying skinned enemy falls as a ragdoll (physics.ragdolls, anim.ragdoll.*)
    add_test(NAME ragdoll_scenario
        COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/ragdoll_scenario.py
                $<TARGET_FILE:stok_player> $<TARGET_FILE:stok_cooker> $<TARGET_FILE:fps_game> ${CMAKE_SOURCE_DIR}/projects/fps_game
                ${CMAKE_SOURCE_DIR}/test_assets)
    set_tests_properties(ragdoll_scenario PROPERTIES LABELS fast TIMEOUT 300)
    # Task 9.1: Collider/RigidBody components become bodies; raycast and trigger events reach fps_game
    add_test(NAME physics_world_scenario
        COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/physics_world_scenario.py
                $<TARGET_FILE:stok_player> $<TARGET_FILE:fps_game> ${CMAKE_SOURCE_DIR}/projects/fps_game)
    set_tests_properties(physics_world_scenario PROPERTIES LABELS fast TIMEOUT 180)
    # Task 9.2: input actions drive a CharacterController, a PlayerCamera follows it (walk, jump, crouch, look, fov cvar)
    add_test(NAME player_character_scenario
        COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/player_character_scenario.py
                $<TARGET_FILE:stok_player> $<TARGET_FILE:fps_game> ${CMAKE_SOURCE_DIR}/projects/fps_game)
    set_tests_properties(player_character_scenario PROPERTIES LABELS fast TIMEOUT 300)
    # Task 9.3: sound table, footsteps, module sounds and bus volumes through the offline --audio-dump of a normal run
    add_test(NAME audio_runtime_scenario
        COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/audio_runtime_scenario.py
                $<TARGET_FILE:stok_player> $<TARGET_FILE:fps_game> ${CMAKE_SOURCE_DIR}/projects/fps_game)
    set_tests_properties(audio_runtime_scenario PROPERTIES LABELS fast TIMEOUT 300)
endif()

# end-to-end: `stok_cooker scan` on a temporary copy of the sandbox project (JSON report, exit codes, --fix)
add_test(NAME cooker_scan
    COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/cooker_scan.py
            $<TARGET_FILE:stok_cooker> ${CMAKE_SOURCE_DIR}/projects/sandbox)
set_tests_properties(cooker_scan PROPERTIES LABELS fast TIMEOUT 120)

# end-to-end: `stok_cooker cook` imports the test models into .cache/cooked (incremental, deterministic, errors)
add_test(NAME cooker_cook
    COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/cooker_cook.py
            $<TARGET_FILE:stok_cooker> ${CMAKE_SOURCE_DIR}/projects/sandbox ${CMAKE_SOURCE_DIR}/test_assets/models)
set_tests_properties(cooker_cook PROPERTIES LABELS fast TIMEOUT 120)

# Task 11.9b (decision 104): the lightmap baker end to end on the gi_box Cornell box (reference numbers, determinism, refusal without ray query)
add_test(NAME lightmap_bake
    COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/lightmap_bake.py
            $<TARGET_FILE:stok_player> $<TARGET_FILE:stok_cooker> ${CMAKE_CURRENT_SOURCE_DIR}/golden/gi_box_reference.json)
set_tests_properties(lightmap_bake PROPERTIES LABELS fast TIMEOUT 300)

# importer libraries (fastgltf, meshoptimizer, ...) belong to the cooker side only: neither the engine nor the player may link them.
# The generator expressions list what each target links; stok_importers is the control that proves the check sees them.
add_test(NAME importer_link_check
    COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/importer_link_check.py
            "stok_engine=$<TARGET_PROPERTY:stok_engine,LINK_LIBRARIES>;$<TARGET_PROPERTY:stok_engine,INTERFACE_LINK_LIBRARIES>"
            "stok_player=$<TARGET_PROPERTY:stok_player,LINK_LIBRARIES>;$<TARGET_PROPERTY:stok_player,INTERFACE_LINK_LIBRARIES>"
            "stok_importers=$<TARGET_PROPERTY:stok_importers,LINK_LIBRARIES>;$<TARGET_PROPERTY:stok_importers,INTERFACE_LINK_LIBRARIES>")
set_tests_properties(importer_link_check PROPERTIES LABELS fast)

# golden images: the compare tool, and an end-to-end check (player --screenshot -> compare tool -> committed golden)
add_executable(stok_golden_compare golden/golden_compare.cpp)
target_link_libraries(stok_golden_compare PRIVATE stok::engine)
stok_target_defaults(stok_golden_compare)
# Task 6.1: the real editor, headless: exit codes, stats, the default window layout against a golden screenshot, the saved layout
add_test(NAME editor_smoke
    COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/editor_smoke.py
            $<TARGET_FILE:stok_editor> $<TARGET_FILE:stok_player> $<TARGET_FILE:stok_golden_compare> ${CMAKE_CURRENT_SOURCE_DIR}/golden)
set_tests_properties(editor_smoke PROPERTIES LABELS fast TIMEOUT 300)

add_test(NAME golden_clear_color
    COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/golden/golden_check.py
            $<TARGET_FILE:stok_player> $<TARGET_FILE:stok_golden_compare> ${CMAKE_CURRENT_SOURCE_DIR}/golden)
set_tests_properties(golden_clear_color PROPERTIES LABELS fast TIMEOUT 240)

# Task 3.3b: cooked models drawn by the player (base colour and normals views) against committed golden images
add_test(NAME golden_models
    COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/golden/model_golden.py
            $<TARGET_FILE:stok_player> $<TARGET_FILE:stok_cooker> $<TARGET_FILE:stok_golden_compare>
            ${CMAKE_SOURCE_DIR}/projects/sandbox ${CMAKE_SOURCE_DIR}/test_assets/models ${CMAKE_CURRENT_SOURCE_DIR}/golden)
set_tests_properties(golden_models PROPERTIES LABELS fast TIMEOUT 180)

# Task 5.2: normal-map orientation on the Khronos NormalTangentTest model (cooked tangents, lit); SKIPPED (77) when not downloaded
add_test(NAME golden_normal_tangent
    COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/golden/normal_tangent_golden.py
            $<TARGET_FILE:stok_player> $<TARGET_FILE:stok_cooker> $<TARGET_FILE:stok_golden_compare>
            ${CMAKE_SOURCE_DIR}/projects/sandbox ${CMAKE_SOURCE_DIR}/test_assets/external/normal_tangent_test ${CMAKE_CURRENT_SOURCE_DIR}/golden
            ${CMAKE_BINARY_DIR}/normal_tangent_work)
set_tests_properties(golden_normal_tangent PROPERTIES LABELS fast TIMEOUT 300 SKIP_RETURN_CODE 77)

# Task 4.5a: the player loads scene files (the sandbox's start scene, --scene, broken files) and draws them from entities
add_test(NAME scene_player
    COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/scene_player.py
            $<TARGET_FILE:stok_player> $<TARGET_FILE:stok_cooker> ${CMAKE_SOURCE_DIR}/projects/sandbox)
set_tests_properties(scene_player PROPERTIES LABELS fast TIMEOUT 300)

# Task 4.5b: a scene built in code, saved, loaded and re-saved by new player processes: byte-identical files, identical screenshots
add_test(NAME scene_roundtrip
    COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/scene_roundtrip.py
            $<TARGET_FILE:stok_tests> $<TARGET_FILE:stok_player> $<TARGET_FILE:stok_cooker> $<TARGET_FILE:stok_golden_compare>
            ${CMAKE_SOURCE_DIR}/projects/sandbox ${CMAKE_CURRENT_SOURCE_DIR}/golden)
set_tests_properties(scene_roundtrip PROPERTIES LABELS fast TIMEOUT 300)

# Task 3.8: Sponza (third party, fetched by tools/fetch_test_assets.py) cooked, loaded and compared with goldens; SKIPPED when the data is
# missing. The work folder in the build tree keeps the cooked scene, so only the first run cooks (about 3.5 minutes). SKIPPED in the
# unoptimized debug (ASan) build: its cooker needs more than 15 minutes for the 69 BC7 textures, and the player side runs in dev/release.
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    set(STOK_SPONZA_SKIP --skip "the debug build's unoptimized cooker is too slow for 69 BC7 textures; run golden_sponza in dev or release")
endif()
add_test(NAME golden_sponza
    COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/golden/sponza_golden.py
            $<TARGET_FILE:stok_player> $<TARGET_FILE:stok_cooker> $<TARGET_FILE:stok_golden_compare>
            ${CMAKE_SOURCE_DIR}/projects/sandbox ${CMAKE_SOURCE_DIR}/test_assets/external/sponza ${CMAKE_CURRENT_SOURCE_DIR}/golden
            ${CMAKE_BINARY_DIR}/sponza_work ${STOK_SPONZA_SKIP})
set_tests_properties(golden_sponza PROPERTIES LABELS "slow" TIMEOUT 1200 SKIP_RETURN_CODE 77)

# Task 9.0: the Phase 9 CC0 art (fetched like Sponza) cooks, and a wall, the rigged enemy and the blaster load headless; SKIPPED without
# the data. The work folder in the build tree keeps the cook (about 30 s the first time).
add_test(NAME cc0_assets
    COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/cc0_assets.py
            $<TARGET_FILE:stok_player> $<TARGET_FILE:stok_cooker> ${CMAKE_SOURCE_DIR}/projects/sandbox
            ${CMAKE_SOURCE_DIR}/test_assets/external ${CMAKE_BINARY_DIR}/cc0_work)
set_tests_properties(cc0_assets PROPERTIES LABELS fast TIMEOUT 600 SKIP_RETURN_CODE 77)

# Task 9.4: the fetched skeleton enemy plays "Walking_A" through the Animator component and is compared at two fixed times; SKIPPED without the data.
add_test(NAME golden_enemy_pose
    COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/golden/enemy_pose_golden.py
            $<TARGET_FILE:stok_player> $<TARGET_FILE:stok_cooker> $<TARGET_FILE:stok_golden_compare>
            ${CMAKE_SOURCE_DIR}/projects/sandbox ${CMAKE_SOURCE_DIR}/test_assets/external ${CMAKE_CURRENT_SOURCE_DIR}/golden
            ${CMAKE_BINARY_DIR}/cc0_work)
set_tests_properties(golden_enemy_pose PROPERTIES LABELS fast TIMEOUT 600 SKIP_RETURN_CODE 77)

# Task 9.5: the fps_game HUD (RmlUi through the ui_rml pass) at 320x180 with known values; a changed data value changes the pixels
add_test(NAME golden_hud
    COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/golden/hud_golden.py
            $<TARGET_FILE:stok_player> $<TARGET_FILE:stok_golden_compare>
            ${CMAKE_SOURCE_DIR}/projects/fps_game ${CMAKE_CURRENT_SOURCE_DIR}/golden ${CMAKE_BINARY_DIR}/hud_work)
set_tests_properties(golden_hud PROPERTIES LABELS fast TIMEOUT 120)

# Phase 11 (decision 091): one golden image per visual feature (motion vectors, TAA, ...); --update rewrites them
add_test(NAME golden_visuals
    COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/golden/visuals_golden.py
            $<TARGET_FILE:stok_player> $<TARGET_FILE:stok_golden_compare> ${CMAKE_CURRENT_SOURCE_DIR}/golden)
set_tests_properties(golden_visuals PROPERTIES LABELS fast TIMEOUT 600)

# Task 10.0: the performance overlay with frozen numbers at 320x180
add_test(NAME golden_perf_overlay
    COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/golden/perf_overlay_golden.py
            $<TARGET_FILE:stok_player> $<TARGET_FILE:stok_golden_compare>
            ${CMAKE_CURRENT_SOURCE_DIR}/golden ${CMAKE_BINARY_DIR}/perf_overlay_work)
set_tests_properties(golden_perf_overlay PROPERTIES LABELS fast TIMEOUT 120)

# Task 9.6: the fps_game main menu and settings menu at 640x360
add_test(NAME golden_menu
    COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/golden/menu_golden.py
            $<TARGET_FILE:stok_player> $<TARGET_FILE:stok_golden_compare>
            ${CMAKE_SOURCE_DIR}/projects/fps_game ${CMAKE_CURRENT_SOURCE_DIR}/golden ${CMAKE_BINARY_DIR}/menu_golden_work)
set_tests_properties(golden_menu PROPERTIES LABELS fast TIMEOUT 120)

# Task 7.9: the audio demo renders offline deterministically and pans; the device path runs against SDL's dummy audio driver
add_test(NAME audio_demo
    COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/audio_demo.py $<TARGET_FILE:stok_player>)
set_tests_properties(audio_demo PROPERTIES LABELS fast TIMEOUT 120)

# Task 3.9: the player's fly camera driven by scripted input (exact distances with --fixed-dt)
add_test(NAME fly_camera
    COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/fly_camera.py $<TARGET_FILE:stok_player>)
set_tests_properties(fly_camera PROPERTIES LABELS fast TIMEOUT 300)

# Task 3.7: hot reload end to end (the player watches a project while the script changes a PNG, then breaks it). Hot reload exists only
# in development builds (STOK_DEVELOPMENT, the dev preset); elsewhere the test is SKIPPED.
if(NOT STOK_DEVELOPMENT)
    set(STOK_HOT_RELOAD_SKIP --skip "hot reload is compiled only into development builds (STOK_DEVELOPMENT, the dev preset)")
endif()
add_test(NAME hot_reload
    COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/hot_reload.py
            $<TARGET_FILE:stok_player> $<TARGET_FILE:stok_cooker> ${CMAKE_SOURCE_DIR}/projects/sandbox ${STOK_HOT_RELOAD_SKIP})
set_tests_properties(hot_reload PROPERTIES LABELS fast TIMEOUT 300 SKIP_RETURN_CODE 77)

# Task 12.4: install the SDK, build a template project's module against it, run it (release builds only: the SDK is for release modules)
if(CMAKE_BUILD_TYPE STREQUAL "Release")
    add_test(NAME sdk_scenario
        COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/sdk_scenario.py ${CMAKE_BINARY_DIR} ${CMAKE_SOURCE_DIR})
    set_tests_properties(sdk_scenario PROPERTIES LABELS slow TIMEOUT 1800 SKIP_RETURN_CODE 77)
    # the menu tutorial page end to end: its code blocks are built and played headless (Task H6)
    add_test(NAME tutorial_scenario COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/tutorial_scenario.py ${CMAKE_BINARY_DIR} ${CMAKE_SOURCE_DIR})
    set_tests_properties(tutorial_scenario PROPERTIES LABELS slow TIMEOUT 1800 SKIP_RETURN_CODE 77)
    # the engine manual's code examples (docs/manual/manual.html) built against the SDK and played headless (Task 13.10)
    add_test(NAME manual_examples COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/manual_scenario.py ${CMAKE_BINARY_DIR} ${CMAKE_SOURCE_DIR})
    set_tests_properties(manual_examples PROPERTIES LABELS slow TIMEOUT 1800 SKIP_RETURN_CODE 77)
endif()

# Task 13.10: the manual names every public module, facade function, cvar and component
add_test(NAME manual_coverage COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/manual_coverage.py --player $<TARGET_FILE:stok_player>)
set_tests_properties(manual_coverage PROPERTIES LABELS fast TIMEOUT 300)
