# Compile settings for targets we own. Never apply these to third-party code.
function(stok_target_defaults target)
    if(MSVC)
        target_compile_options(${target} PRIVATE
            /W4 /WX            # warnings are errors in our own code
            /permissive-       # standard conformance
            /Zc:__cplusplus    # report the real C++ version in __cplusplus
            /utf-8
            /wd4251 /wd4275)   # STL members in exported classes: engine, player and modules share one compiler and CRT (decision 060)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()

    # STOK_DEVELOPMENT is set by the "dev" preset (optimized, asserts and validation stay on)
    if(STOK_DEVELOPMENT)
        target_compile_definitions(${target} PRIVATE STOK_DEVELOPMENT=1)
    endif()

    if(STOK_ASAN)
        if(MSVC)
            target_compile_options(${target} PRIVATE /fsanitize=address)
            # vk-bootstrap is a static library built without ASan (its vcpkg port allows no DLL); MSVC refuses to link
            # STL containers with and without ASan annotations into one binary (LNK2038 annotate_string/annotate_vector).
            # Container-overflow checks inside std::vector/std::string capacity are lost; heap overflows and
            # use-after-free are still caught (decision 013).
            target_compile_definitions(${target} PRIVATE _DISABLE_VECTOR_ANNOTATION _DISABLE_STRING_ANNOTATION)
            # the ASan runtime DLL is only on PATH inside a VS dev shell; put it next to the exe
            get_target_property(type ${target} TYPE)
            if(type STREQUAL "EXECUTABLE")
                get_filename_component(msvc_bin_dir ${CMAKE_CXX_COMPILER} DIRECTORY)
                add_custom_command(TARGET ${target} POST_BUILD
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different
                        ${msvc_bin_dir}/clang_rt.asan_dynamic-x86_64.dll $<TARGET_FILE_DIR:${target}>
                    VERBATIM)
            endif()
        else()
            target_compile_options(${target} PRIVATE -fsanitize=address -fno-omit-frame-pointer)
            target_link_options(${target} PRIVATE -fsanitize=address)
        endif()
    endif()
endfunction()
