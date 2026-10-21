# Compiles every top-level shaders/*.slang to <build>/bin/engine_assets/shaders/<name>.spv (the player
# mounts engine_assets as engine://, so the renderer loads engine://shaders/<name>.spv) with slangc.
# A shader error makes slangc exit non-zero, so it fails the build like a C++ error.
# Entry points are declared in the shader with [shader("...")], so no -entry/-stage flags.
#
# Defines the target stok_shaders (part of ALL; the programs depend on it).
find_program(STOK_SLANGC slangc HINTS $ENV{VULKAN_SDK}/Bin REQUIRED)

set(STOK_SHADER_SOURCE_DIR ${CMAKE_SOURCE_DIR}/shaders)
set(STOK_SHADER_OUTPUT_DIR ${CMAKE_BINARY_DIR}/bin/engine_assets/shaders)

file(GLOB STOK_SHADER_SOURCES CONFIGURE_DEPENDS ${STOK_SHADER_SOURCE_DIR}/*.slang)

set(STOK_SHADER_BINARIES)
foreach(shader ${STOK_SHADER_SOURCES})
    get_filename_component(shader_name ${shader} NAME_WE)
    set(shader_out ${STOK_SHADER_OUTPUT_DIR}/${shader_name}.spv)
    # slangc lists the files the shader imports/includes in the depfile, so editing one rebuilds
    set(shader_depfile ${CMAKE_BINARY_DIR}/shader_deps/${shader_name}.d)
    add_custom_command(
        OUTPUT ${shader_out}
        COMMAND ${CMAKE_COMMAND} -E make_directory ${STOK_SHADER_OUTPUT_DIR}
        COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/shader_deps
        COMMAND ${STOK_SLANGC} ${shader}
                -target spirv -profile spirv_1_6 -warnings-as-errors all
                # 41012 "profile implicitly upgraded": slang reports capabilities (sparse residency, ...) that
                # NonUniformResourceIndex on a texture array does not put in the SPIR-V; spirv-val checks the output
                -warnings-disable 41012
                -depfile ${shader_depfile}
                -o ${shader_out}
        DEPENDS ${shader}
        DEPFILE ${shader_depfile}
        COMMENT "slangc ${shader_name}.slang"
        VERBATIM)
    list(APPEND STOK_SHADER_BINARIES ${shader_out})
endforeach()

add_custom_target(stok_shaders ALL DEPENDS ${STOK_SHADER_BINARIES})
