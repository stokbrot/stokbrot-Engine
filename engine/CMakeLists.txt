find_package(nlohmann_json CONFIG REQUIRED)
find_package(spdlog CONFIG REQUIRED)
find_package(enkiTS CONFIG REQUIRED)
find_package(SDL3 CONFIG REQUIRED)
find_package(volk CONFIG REQUIRED)
find_package(vk-bootstrap CONFIG REQUIRED)
find_package(VulkanMemoryAllocator CONFIG REQUIRED)
find_package(imgui CONFIG REQUIRED)           # the UI overlay (Task 2.12b)
find_package(glm CONFIG REQUIRED)             # math types in the public API (camera, Task 2.8)
find_path(STB_INCLUDE_DIR stb_image.h REQUIRED) # header-only; PNG read/write in src/core/image.cpp
find_package(EnTT CONFIG REQUIRED)            # the entity registry, public: systems iterate its views (Task 4.1, decision 026)
find_package(xxHash CONFIG REQUIRED)          # asset content hashes (src/asset, Task 3.1)
find_package(RecastNavigation CONFIG REQUIRED) # navmesh build and queries (src/nav, Task 7.10, decision 057); private
find_package(RmlUi CONFIG REQUIRED)          # the game UI: documents, layout, text (src/runtime/ui_runtime.cpp, Task 9.5, decision 071); private
find_package(Jolt CONFIG REQUIRED)            # the physics world (src/physics, Task 7.3, decision 048); private: no public header includes Jolt

if(STOK_SHARED_ENGINE)
    set(STOK_ENGINE_LIBRARY_TYPE SHARED)
else()
    set(STOK_ENGINE_LIBRARY_TYPE STATIC)
endif()
add_library(stok_engine ${STOK_ENGINE_LIBRARY_TYPE}
    src/asset/asset_database.cpp
    src/asset/asset_manager.cpp
    src/asset/asset_watcher.cpp
    src/asset/process.cpp
    src/asset/cooked_asset.cpp
    src/core/guid.cpp
    src/core/localization.cpp
    src/asset/model_asset.cpp
    src/asset/material_asset.cpp
    src/asset/material_source.cpp
    src/asset/material_loader.cpp
    src/asset/model_loader.cpp
    src/asset/texture_asset.cpp
    src/asset/texture_loader.cpp
    src/core/alloc_hook.cpp
    src/core/assert.cpp
    src/core/core_cvars.cpp
    src/core/crash.cpp
    src/core/pak.cpp
    src/core/event_bus.cpp
    src/anim/animator.cpp
    src/anim/blend_space.cpp
    src/audio/audio_mixer.cpp
    src/nav/nav_crowd.cpp
    src/nav/nav_mesh.cpp
    src/audio/sound.cpp
    src/audio/stb_vorbis_impl.cpp
    src/anim/clip.cpp
    src/anim/ik.cpp
    src/anim/skeleton.cpp
    src/core/camera_rig.cpp
    src/core/debug_draw.cpp
    src/core/cvar.cpp
    src/core/frame_clock.cpp
    src/core/frame_stats.cpp
    src/core/perf_recorder.cpp
    src/core/benchmark.cpp
    src/core/image.cpp
    src/core/jobs.cpp
    src/core/log.cpp
    src/core/memory.cpp
    src/core/project.cpp
    src/core/version.cpp
    src/core/vfs.cpp
    src/game/data_store.cpp
    src/game/particle_library.cpp
    src/game/gameplay.cpp
    src/game/game_module.cpp
    src/gpu/gpu_compute.cpp
    src/gpu/gpu_device.cpp
    src/gpu/gpu_frames.cpp
    src/gpu/gpu_pipeline.cpp
    src/gpu/gpu_probe.cpp
    src/gpu/gpu_resources.cpp
    src/gpu/gpu_swapchain.cpp
    src/gpu/gpu_upload.cpp
    src/gpu/vma_impl.cpp
    src/physics/physics_world.cpp
    src/platform/audio_output.cpp
    src/platform/dynamic_library.cpp
    src/platform/input.cpp
    src/platform/input_actions.cpp
    src/platform/input_script.cpp
    src/platform/input_trace.cpp
    src/platform/sdl_input.cpp
    src/platform/window.cpp
    src/render/camera.cpp
    src/render/environment.cpp
    src/render/geometry_arena.cpp
    src/render/meshlets.cpp
    src/render/motion_vectors.cpp
    src/render/light_clusters.cpp
    src/render/particles.cpp
    src/render/gpu_culling.cpp
    src/render/hiz.cpp
    src/render/color_grading.cpp
    src/render/post.cpp
    src/render/quality.cpp
    src/render/skinning.cpp
    src/render/gtao.cpp
    src/render/camera_fx.cpp
    src/render/fog.cpp
    src/render/ssr.cpp
    src/render/reflection_probes.cpp
    src/render/lightmap_baker.cpp
    src/render/taa.cpp
    src/render/fsr.cpp
    src/render/hdr_image.cpp
    src/render/render_graph.cpp
    src/render/renderer.cpp
    src/render/shadow_atlas.cpp
    src/render/shadow_cascades.cpp
    src/render/perf_overlay.cpp
    src/render/test_scene.cpp
    src/render/ui_input.cpp
    src/render/ui_theme.cpp
    src/runtime/model_animation.cpp
    src/runtime/physics_runtime.cpp
    src/runtime/nav_runtime.cpp
    src/runtime/player_runtime.cpp
    src/runtime/animation_runtime.cpp
    src/runtime/ragdoll_builder.cpp
    src/runtime/audio_runtime.cpp
    src/runtime/gameplay_glue.cpp
    src/runtime/ui_runtime.cpp
    src/runtime/save_game.cpp
    src/runtime/lightmap_bake.cpp
    src/runtime/scene_lightmaps.cpp
    src/runtime/scene_runtime.cpp
    src/scene/reflection.cpp
    src/scene/data_reflection.cpp
    src/scene/serialization.cpp
    src/scene/prefab.cpp
    src/scene/transform.cpp
    src/scene/world.cpp)
add_library(stok::engine ALIAS stok_engine)

# include/ is the ONLY public include directory; src/ stays private to the engine
target_include_directories(stok_engine
    PUBLIC  ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)

target_include_directories(stok_engine PRIVATE ${STB_INCLUDE_DIR})
set_source_files_properties(src/audio/stb_vorbis_impl.cpp PROPERTIES COMPILE_OPTIONS "/W0;/WX-") # third-party code, no warnings (Task 9.3)

# JSON, the logging backend and Vulkan are implementation details: no public header includes them.
# volk loads Vulkan at run time (no link against vulkan-1.lib); vk-bootstrap brings Vulkan::Headers.
target_link_libraries(stok_engine PRIVATE nlohmann_json::nlohmann_json spdlog::spdlog enkiTS::enkiTS SDL3::SDL3
    volk::volk vk-bootstrap::vk-bootstrap GPUOpen::VulkanMemoryAllocator xxHash::xxhash Jolt::Jolt
    RecastNavigation::Recast RecastNavigation::Detour RmlUi::Core)

if(WIN32)
    target_link_libraries(stok_engine PRIVATE dbghelp) # minidumps (Task 12.3)
endif()

# GLM is PUBLIC on purpose: stok/render/camera.hpp hands out glm::mat4 (CONVENTIONS: GLM math types are part of the API).
target_link_libraries(stok_engine PUBLIC glm::glm)
# EnTT is PUBLIC on purpose: stok/scene/world.hpp hands out the entt::registry (decision 026).
target_link_libraries(stok_engine PUBLIC EnTT::EnTT)
# imgui is PUBLIC on purpose: windows are built with ImGui::... calls in the editor, the player and game code (decision 021).
# The public headers themselves never include imgui.h.
target_link_libraries(stok_engine PUBLIC imgui::imgui)

# Tracy is PUBLIC on purpose: STOK_PROFILE_ZONE expands in the caller's code (stok/core/profile.hpp).
# Linking Tracy::TracyClient is what enables it (the target defines TRACY_ENABLE); OFF = not linked.
if(STOK_TRACY)
    find_package(Tracy CONFIG REQUIRED GLOBAL) # GLOBAL: player, editor, tests use the target through us
    target_link_libraries(stok_engine PUBLIC Tracy::TracyClient)
    target_compile_definitions(stok_engine PUBLIC STOK_TRACY=1)
endif()

# Shared library (Task 8.1, decision 060): STOK_API means dllexport inside the engine and dllimport everywhere else.
if(STOK_SHARED_ENGINE)
    target_compile_definitions(stok_engine PUBLIC STOK_SHARED=1)
    target_compile_definitions(stok_engine PRIVATE STOK_ENGINE_BUILD=1)
endif()

# Only in the DLL: in a static engine the test executable's replacement already sees every allocation.
if(STOK_SHARED_ENGINE AND STOK_COUNT_ALLOCATIONS)
    target_compile_definitions(stok_engine PRIVATE STOK_COUNT_ALLOCATIONS_IN_ENGINE=1)
endif()

# The engine version a game module records at build time (stok/game/game_module.hpp): every target that links the engine gets it.
target_compile_definitions(stok_engine PUBLIC STOK_ENGINE_VERSION="${PROJECT_VERSION}")

target_compile_definitions(stok_engine PRIVATE
    STOK_VERSION_STRING="${PROJECT_VERSION}")

stok_target_defaults(stok_engine)

# SDK install (Task 12.4, decision 114): `cmake --install build/release --prefix <sdk>`. The public headers bring the glm and EnTT headers
# they include (and imgui's, for game-side debug windows), so a game needs nothing but this folder.
install(DIRECTORY include/stok DESTINATION include)
find_path(STOK_DEP_INCLUDE glm/glm.hpp REQUIRED) # the vcpkg include folder (glm, entt and imgui live there)
install(DIRECTORY ${STOK_DEP_INCLUDE}/glm ${STOK_DEP_INCLUDE}/entt DESTINATION include)
install(FILES ${STOK_DEP_INCLUDE}/imgui.h ${STOK_DEP_INCLUDE}/imconfig.h ${STOK_DEP_INCLUDE}/imgui_internal.h ${STOK_DEP_INCLUDE}/imgui_stdlib.h
    ${STOK_DEP_INCLUDE}/imstb_rectpack.h ${STOK_DEP_INCLUDE}/imstb_textedit.h ${STOK_DEP_INCLUDE}/imstb_truetype.h DESTINATION include)
install(FILES $<TARGET_LINKER_FILE:imgui::imgui> DESTINATION lib)
if(STOK_SHARED_ENGINE)
    install(TARGETS stok_engine RUNTIME DESTINATION bin ARCHIVE DESTINATION lib)
    install(FILES $<TARGET_PDB_FILE:stok_engine> DESTINATION bin OPTIONAL)
endif()
