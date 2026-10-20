find_package(nlohmann_json CONFIG REQUIRED)
find_package(spdlog CONFIG REQUIRED)
find_package(enkiTS CONFIG REQUIRED)
find_package(SDL3 CONFIG REQUIRED)
find_package(volk CONFIG REQUIRED)
find_package(vk-bootstrap CONFIG REQUIRED)
find_package(VulkanMemoryAllocator CONFIG REQUIRED)
find_path(STB_INCLUDE_DIR stb_image.h REQUIRED) # header-only; PNG read/write in src/core/image.cpp

add_library(stok_engine STATIC
    src/core/assert.cpp
    src/core/core_cvars.cpp
    src/core/crash.cpp
    src/core/cvar.cpp
    src/core/frame_clock.cpp
    src/core/frame_stats.cpp
    src/core/image.cpp
    src/core/jobs.cpp
    src/core/log.cpp
    src/core/memory.cpp
    src/core/project.cpp
    src/core/version.cpp
    src/core/vfs.cpp
    src/gpu/gpu_device.cpp
    src/gpu/gpu_frames.cpp
    src/gpu/gpu_pipeline.cpp
    src/gpu/gpu_resources.cpp
    src/gpu/gpu_swapchain.cpp
    src/gpu/gpu_upload.cpp
    src/gpu/vma_impl.cpp
    src/platform/input.cpp
    src/platform/input_script.cpp
    src/platform/input_trace.cpp
    src/platform/sdl_input.cpp
    src/platform/window.cpp
    src/render/renderer.cpp
    src/render/test_scene.cpp)
add_library(stok::engine ALIAS stok_engine)

# include/ is the ONLY public include directory; src/ stays private to the engine
target_include_directories(stok_engine
    PUBLIC  ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)

target_include_directories(stok_engine PRIVATE ${STB_INCLUDE_DIR})

# JSON, the logging backend and Vulkan are implementation details: no public header includes them.
# volk loads Vulkan at run time (no link against vulkan-1.lib); vk-bootstrap brings Vulkan::Headers.
target_link_libraries(stok_engine PRIVATE nlohmann_json::nlohmann_json spdlog::spdlog enkiTS::enkiTS SDL3::SDL3
    volk::volk vk-bootstrap::vk-bootstrap GPUOpen::VulkanMemoryAllocator)

# Tracy is PUBLIC on purpose: STOK_PROFILE_ZONE expands in the caller's code (stok/core/profile.hpp).
# Linking Tracy::TracyClient is what enables it (the target defines TRACY_ENABLE); OFF = not linked.
if(STOK_TRACY)
    find_package(Tracy CONFIG REQUIRED GLOBAL) # GLOBAL: player, editor, tests use the target through us
    target_link_libraries(stok_engine PUBLIC Tracy::TracyClient)
    target_compile_definitions(stok_engine PUBLIC STOK_TRACY=1)
endif()

target_compile_definitions(stok_engine PRIVATE
    STOK_VERSION_STRING="${PROJECT_VERSION}")

stok_target_defaults(stok_engine)
