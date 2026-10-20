# Standalone Vulkan triangle (GLFW + render passes) written before the engine existed.
# Kept as a reference for Phase 2; it does not use or link the engine.
find_package(Vulkan REQUIRED COMPONENTS glslc)
find_package(glfw3 CONFIG REQUIRED)
find_package(glm CONFIG REQUIRED)

file(GLOB_RECURSE HELLO_TRIANGLE_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp)
add_executable(hello_triangle ${HELLO_TRIANGLE_SOURCES})
target_include_directories(hello_triangle PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(hello_triangle PRIVATE glfw glm::glm Vulkan::Vulkan)
# pre-engine code: warnings stay visible but are not errors (stok_target_defaults would add /WX)
if(MSVC)
    target_compile_options(hello_triangle PRIVATE /W4 /permissive- /utf-8)
endif()

# compile every shader to SPIR-V next to the exe (code loads "shaders/<name>.spv" relative to the working dir)
file(GLOB HELLO_TRIANGLE_SHADERS CONFIGURE_DEPENDS
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/*.vert
    ${CMAKE_CURRENT_SOURCE_DIR}/shaders/*.frag)
set(SHADER_OUT_DIR $<TARGET_FILE_DIR:hello_triangle>/shaders)
add_custom_command(TARGET hello_triangle POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory ${SHADER_OUT_DIR}
    COMMENT "Compiling hello_triangle shaders"
)
foreach(shader ${HELLO_TRIANGLE_SHADERS})
    get_filename_component(shaderName ${shader} NAME)
    add_custom_command(TARGET hello_triangle POST_BUILD
        COMMAND Vulkan::glslc ${shader} -o ${SHADER_OUT_DIR}/${shaderName}.spv
        VERBATIM
    )
endforeach()
