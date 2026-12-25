cmake_minimum_required(VERSION 3.20)
project(openbros LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(obs_engine INTERFACE)
target_include_directories(obs_engine INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}/engine/include"
)
target_compile_features(obs_engine INTERFACE cxx_std_20)

if(ANDROID)
    target_compile_definitions(obs_engine INTERFACE OBS_HAS_GLES32=1 OBS_HAS_ZLIB=1)
    target_link_libraries(obs_engine INTERFACE EGL GLESv3 z)
elseif(UNIX AND NOT APPLE)
    find_library(OBS_EGL_LIB EGL)
    find_library(OBS_GLESV2_LIB GLESv2)
    if(OBS_EGL_LIB AND OBS_GLESV2_LIB)
        message(STATUS "obs_graphics: real EGL + GLES 3.2 enabled (${OBS_EGL_LIB}; ${OBS_GLESV2_LIB})")
        target_compile_definitions(obs_engine INTERFACE OBS_HAS_GLES32=1)
        target_link_libraries(obs_engine INTERFACE "${OBS_EGL_LIB}" "${OBS_GLESV2_LIB}")
    endif()
    find_package(ZLIB QUIET)
    if(ZLIB_FOUND)
        message(STATUS "obs_recomp: zlib enabled for coui:// & audio DEFLATE extraction")
        target_compile_definitions(obs_engine INTERFACE OBS_HAS_ZLIB=1)
        target_link_libraries(obs_engine INTERFACE ZLIB::ZLIB)
    endif()
endif()

option(OPENBROS_REQUIRE_GLES_ZLIB "Fail configuration without GLES and zlib, instead of testing less" OFF)
if(OPENBROS_REQUIRE_GLES_ZLIB)
    get_target_property(_obs_definitions obs_engine INTERFACE_COMPILE_DEFINITIONS)
    if(NOT "OBS_HAS_GLES32=1" IN_LIST _obs_definitions OR NOT "OBS_HAS_ZLIB=1" IN_LIST _obs_definitions)
        message(FATAL_ERROR "EGL, GLESv2 or zlib is missing: the tests that need them would be left out")
    endif()
endif()

option(OPENBROS_BUILD_TESTS "Build the OpenBros C++20 unit test binaries" ON)
option(OPENBROS_BUILD_HEADER_CHECKS "Compile every engine header standalone" OFF)
option(OPENBROS_SANITIZE "Build tests with AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
option(OPENBROS_ENABLE_LLVM "Enable LLVM 18 + LLD + Zydis PE32 static recompiler targets" OFF)
option(OPENBROS_REQUIRE_RECOMP_CORPUS "Fail configuration when the 32-bit PE32 corpus cannot be built" OFF)
option(OPENBROS_BUILD_ANDROID_JNI "Build the Android ARM64 libopenbros_jni.so bridge" OFF)

get_property(_obs_multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
if(NOT _obs_multi_config AND NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
endif()

if(OPENBROS_SANITIZE AND NOT MSVC)
    add_compile_options(-fsanitize=address,undefined -fno-sanitize-recover=undefined
                        -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address,undefined)
endif()

function(obs_apply_strict_warnings target)
    if(MSVC)
        target_compile_options("${target}" PRIVATE /W4 /WX /utf-8)
    else()
        target_compile_options("${target}" PRIVATE -Wall -Wextra -Werror)
    endif()
endfunction()

if(OPENBROS_BUILD_ANDROID_JNI)
    add_library(openbros_jni SHARED
        engine/src/platform/android_jni.cpp
        engine/src/platform/perf_hint.cpp
    )
    target_link_libraries(openbros_jni PRIVATE obs_engine)
    if(ANDROID)
        target_link_libraries(openbros_jni PRIVATE android log aaudio mediandk)
    endif()
    obs_apply_strict_warnings(openbros_jni)
endif()

if(OPENBROS_BUILD_HEADER_CHECKS)
    file(GLOB_RECURSE OBS_HEADERS CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/engine/include/*.h"
    )
    set(_header_check_sources)
    foreach(_hdr IN LISTS OBS_HEADERS)
        file(RELATIVE_PATH _rel "${CMAKE_CURRENT_SOURCE_DIR}/engine/include" "${_hdr}")
        string(REGEX REPLACE "[^A-Za-z0-9_]" "_" _stem "${_rel}")
        set(_stub "${CMAKE_CURRENT_BINARY_DIR}/header_checks/${_stem}.cpp")
        file(WRITE "${_stub}" "#include \"${_rel}\"\n")
        list(APPEND _header_check_sources "${_stub}")
    endforeach()
    add_library(obs_header_checks OBJECT ${_header_check_sources})
    target_link_libraries(obs_header_checks PRIVATE obs_engine)
    obs_apply_strict_warnings(obs_header_checks)
endif()

if(OPENBROS_BUILD_TESTS)
    enable_testing()

    add_executable(pe32_arena_test
        engine/tests/pe32_arena_test.cpp
    )
    target_link_libraries(pe32_arena_test PRIVATE obs_engine)
    obs_apply_strict_warnings(pe32_arena_test)
    add_test(NAME pe32_arena_test COMMAND pe32_arena_test)

    add_executable(m2_shims_test
        engine/tests/m2_shims_test.cpp
    )
    target_link_libraries(m2_shims_test PRIVATE obs_engine)
    obs_apply_strict_warnings(m2_shims_test)
    add_test(NAME m2_shims_test COMMAND m2_shims_test)

    add_executable(m3_gles32_test
        engine/tests/m3_gles32_test.cpp
    )
    target_link_libraries(m3_gles32_test PRIVATE obs_engine)
    obs_apply_strict_warnings(m3_gles32_test)
    add_test(NAME m3_gles32_test COMMAND m3_gles32_test)

    add_executable(m4_coherent_test
        engine/tests/m4_coherent_test.cpp
    )
    target_link_libraries(m4_coherent_test PRIVATE obs_engine)
    obs_apply_strict_warnings(m4_coherent_test)
    add_test(NAME m4_coherent_test COMMAND m4_coherent_test)

    add_executable(m5_audio_input_test
        engine/tests/m5_audio_input_test.cpp
    )
    target_link_libraries(m5_audio_input_test PRIVATE obs_engine)
    obs_apply_strict_warnings(m5_audio_input_test)
    add_test(NAME m5_audio_input_test COMMAND m5_audio_input_test)

    add_executable(m6_vfs_mods_saves_test
        engine/tests/m6_vfs_mods_saves_test.cpp
    )
    target_link_libraries(m6_vfs_mods_saves_test PRIVATE obs_engine)
    obs_apply_strict_warnings(m6_vfs_mods_saves_test)
    add_test(NAME m6_vfs_mods_saves_test COMMAND m6_vfs_mods_saves_test)

    add_executable(m7_perf_diag_test
        engine/tests/m7_perf_diag_test.cpp
    )
    target_link_libraries(m7_perf_diag_test PRIVATE obs_engine)
    obs_apply_strict_warnings(m7_perf_diag_test)
    add_test(NAME m7_perf_diag_test COMMAND m7_perf_diag_test)

    add_executable(m8_android_runtime_test
        engine/tests/m8_android_runtime_test.cpp
    )
    target_link_libraries(m8_android_runtime_test PRIVATE obs_engine ${CMAKE_DL_LIBS})
    obs_apply_strict_warnings(m8_android_runtime_test)
    add_library(obs_fake_batch MODULE engine/tests/fake_batch.cpp)
    target_include_directories(obs_fake_batch PRIVATE engine/include)
    target_compile_features(obs_fake_batch PRIVATE cxx_std_20)
    target_link_libraries(obs_fake_batch PRIVATE ${CMAKE_DL_LIBS})
    obs_apply_strict_warnings(obs_fake_batch)
    add_dependencies(m8_android_runtime_test obs_fake_batch)
    target_compile_definitions(m8_android_runtime_test PRIVATE
        "OPENBROS_FAKE_BATCH=\"$<TARGET_FILE:obs_fake_batch>\"")
    add_test(NAME m8_android_runtime_test COMMAND m8_android_runtime_test)
endif()

if(OPENBROS_ENABLE_LLVM)
    find_package(LLVM REQUIRED CONFIG)
    find_package(LLD REQUIRED CONFIG HINTS "${LLVM_DIR}/../lld")
    message(STATUS "obs_recomp: LLVM ${LLVM_PACKAGE_VERSION} (${LLVM_DIR})")
    if(ANDROID)
        set(_obs_llvm_target_components aarch64codegen aarch64desc aarch64info aarch64utils)
    else()
        set(_obs_llvm_target_components nativecodegen aarch64codegen aarch64desc aarch64info aarch64utils)
    endif()
    llvm_map_components_to_libnames(_obs_llvm_libs
        core passes support target mc object option codegen ${_obs_llvm_target_components})
    separate_arguments(_obs_llvm_defs NATIVE_COMMAND "${LLVM_DEFINITIONS}")

    # Zydis 4.1.0 amalgamated x86 decoder (MIT, SHA-256 pinned, matching OpenWSE2).
    set(OBS_ZYDIS_URL
        "https://github.com/zyantific/zydis/releases/download/v4.1.0/zydis-amalgamated.tar.gz")
    set(OBS_ZYDIS_SHA256 "aa9b82be3a37a2998bd8e16cf583bbf2b6c3d80e97dc20504169dc32ca1ced59")
    if(NOT DEFINED OPENBROS_ZYDIS_SOURCE_DIR AND
       EXISTS "/root/wse/build-recomp/_third_party/zydis/amalgamated-dist/Zydis.c")
        set(OPENBROS_ZYDIS_SOURCE_DIR "/root/wse/build-recomp/_third_party/zydis/amalgamated-dist")
    endif()
    if(DEFINED OPENBROS_ZYDIS_SOURCE_DIR)
        set(obs_zydis_src_dir "${OPENBROS_ZYDIS_SOURCE_DIR}")
    else()
        set(obs_zydis_tp_dir "${CMAKE_CURRENT_BINARY_DIR}/_third_party/zydis")
        set(obs_zydis_tar "${obs_zydis_tp_dir}/zydis-amalgamated-4.1.0.tar.gz")
        set(obs_zydis_src_dir "${obs_zydis_tp_dir}/amalgamated-dist")
        file(MAKE_DIRECTORY "${obs_zydis_tp_dir}")
        if(NOT EXISTS "${obs_zydis_tar}")
            message(STATUS "Downloading zydis-amalgamated 4.1.0 (SHA-256 verified)...")
            file(DOWNLOAD "${OBS_ZYDIS_URL}" "${obs_zydis_tar}"
                 EXPECTED_HASH "SHA256=${OBS_ZYDIS_SHA256}" TLS_VERIFY ON
                 STATUS _obs_zydis_dl_status)
            list(GET _obs_zydis_dl_status 0 _obs_zydis_dl_code)
            if(NOT _obs_zydis_dl_code EQUAL 0)
                file(REMOVE "${obs_zydis_tar}")
                message(FATAL_ERROR "Failed to download Zydis: ${_obs_zydis_dl_status}")
            endif()
        endif()
        if(NOT EXISTS "${obs_zydis_src_dir}/Zydis.c")
            file(ARCHIVE_EXTRACT INPUT "${obs_zydis_tar}" DESTINATION "${obs_zydis_tp_dir}")
        endif()
    endif()
    add_library(obs_zydis STATIC "${obs_zydis_src_dir}/Zydis.c")
    set_target_properties(obs_zydis PROPERTIES POSITION_INDEPENDENT_CODE ON LINKER_LANGUAGE C)
    target_include_directories(obs_zydis SYSTEM PUBLIC "${obs_zydis_src_dir}")
    target_compile_definitions(obs_zydis PUBLIC ZYDIS_STATIC_BUILD ZYCORE_STATIC_BUILD)
    if(CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(obs_zydis PRIVATE -w)
    endif()

    add_library(obs_recomp STATIC
        engine/src/recomp/llvm_common.cpp
        engine/src/recomp/discover32.cpp
        engine/src/recomp/lift32.cpp
        engine/src/recomp/lift32_int.cpp
        engine/src/recomp/lift32_x87.cpp
        engine/src/recomp/lift32_sse.cpp
        engine/src/recomp/lift32_string.cpp
        engine/src/recomp/module_reuse.cpp
        engine/src/recomp/translate_game.cpp
    )
    set_target_properties(obs_recomp PROPERTIES POSITION_INDEPENDENT_CODE ON)
    target_include_directories(obs_recomp PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/engine/src/recomp")
    target_include_directories(obs_recomp SYSTEM PRIVATE ${LLVM_INCLUDE_DIRS} ${LLD_INCLUDE_DIRS})
    target_compile_definitions(obs_recomp PRIVATE ${_obs_llvm_defs})
    if(NOT LLVM_ENABLE_RTTI)
        target_compile_options(obs_recomp PRIVATE -fno-rtti)
    endif()
    target_link_libraries(obs_recomp PUBLIC obs_engine obs_zydis
                          PRIVATE lldELF lldCommon ${_obs_llvm_libs} ${CMAKE_DL_LIBS})
    obs_apply_strict_warnings(obs_recomp)

    # A program, though it is named like a library: Android only unpacks and starts files with such names.
    add_executable(obs_translate tools/translate_game_main.cpp)
    target_link_libraries(obs_translate PRIVATE obs_recomp ${CMAKE_DL_LIBS})
    obs_apply_strict_warnings(obs_translate)
    if(ANDROID)
        set_target_properties(obs_translate PROPERTIES OUTPUT_NAME "libobs_translate.so")
        target_link_options(obs_translate PRIVATE -Wl,--gc-sections -Wl,--as-needed -s)
    endif()

    if(NOT ANDROID)
        add_executable(m1_coverage_report tools/m1_coverage_report.cpp)
        target_link_libraries(m1_coverage_report PRIVATE obs_recomp ${CMAKE_DL_LIBS})
        obs_apply_strict_warnings(m1_coverage_report)

        add_executable(m2_headless_boot tools/m2_headless_boot.cpp)
        target_link_libraries(m2_headless_boot PRIVATE obs_recomp ${CMAKE_DL_LIBS})
        obs_apply_strict_warnings(m2_headless_boot)
    endif()

    if(OPENBROS_BUILD_TESTS AND NOT ANDROID)
        add_executable(recomp32_llvm_test engine/tests/recomp32_llvm_test.cpp)
        target_link_libraries(recomp32_llvm_test PRIVATE obs_recomp ${CMAKE_DL_LIBS})
        obs_apply_strict_warnings(recomp32_llvm_test)
        add_test(NAME recomp32_llvm_test COMMAND recomp32_llvm_test)

        find_program(OBS_CORPUS_CLANG NAMES clang-18 clang HINTS "${LLVM_TOOLS_BINARY_DIR}")
        find_program(OBS_CORPUS_LLD_LINK NAMES lld-link-18 lld-link HINTS "${LLVM_TOOLS_BINARY_DIR}")

        # The same code on the processor and translated: needs one that runs 32-bit x86.
        find_program(OBS_SNIPPET_LLD NAMES ld.lld-18 ld.lld HINTS "${LLVM_TOOLS_BINARY_DIR}")
        find_program(OBS_SNIPPET_OBJCOPY NAMES llvm-objcopy-18 llvm-objcopy HINTS "${LLVM_TOOLS_BINARY_DIR}")
        find_package(Python3 COMPONENTS Interpreter)
        if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR STREQUAL "x86_64" AND NOT OPENBROS_SANITIZE
           AND OBS_CORPUS_CLANG AND OBS_SNIPPET_LLD AND OBS_SNIPPET_OBJCOPY AND Python3_Interpreter_FOUND)
            set(_snippets "${CMAKE_CURRENT_BINARY_DIR}/translator_snippets")
            file(MAKE_DIRECTORY "${_snippets}")
            set(_make_snippets "${CMAKE_CURRENT_SOURCE_DIR}/engine/tests/translator/make_snippets.py")
            add_custom_command(
                OUTPUT "${_snippets}/snippets.txt"
                COMMAND "${Python3_EXECUTABLE}" "${_make_snippets}" "${OBS_CORPUS_CLANG}" "${OBS_SNIPPET_LLD}"
                        "${OBS_SNIPPET_OBJCOPY}" "${_snippets}"
                DEPENDS "${_make_snippets}"
                COMMENT "translator snippets" VERBATIM)
            add_executable(translator_snippets_test engine/tests/translator/translator_snippets_test.cpp
                           "${_snippets}/snippets.txt")
            target_link_libraries(translator_snippets_test PRIVATE obs_recomp ${CMAKE_DL_LIBS})
            obs_apply_strict_warnings(translator_snippets_test)
            foreach(_mode game strict)
                add_test(NAME translator_snippets_${_mode}
                         COMMAND translator_snippets_test "${_snippets}" 20 ${_mode})
            endforeach()
        elseif(OPENBROS_REQUIRE_RECOMP_CORPUS AND CMAKE_SYSTEM_PROCESSOR STREQUAL "x86_64" AND NOT OPENBROS_SANITIZE)
            message(FATAL_ERROR "The translator snippets need clang-18, ld.lld-18, llvm-objcopy-18 and Python 3")
        endif()
        if(OBS_CORPUS_CLANG AND OBS_CORPUS_LLD_LINK)
            set(_cdir "${CMAKE_CURRENT_BINARY_DIR}/recomp_corpus32")
            file(MAKE_DIRECTORY "${_cdir}")
            set(_cexe "${_cdir}/corpus32.exe")
            set(_cdll "${_cdir}/corpus32_dll.dll")
            set(_ccommon --target=i686-pc-windows-msvc -O2 -ffreestanding -fno-builtin
                         -fno-stack-protector -Wall -Wextra -Werror)

            set(_dll_obj "${_cdir}/dll32_corpus.obj")
            add_custom_command(
                OUTPUT "${_dll_obj}"
                COMMAND "${OBS_CORPUS_CLANG}" ${_ccommon} -mno-sse -mno-sse2 -c
                        "${CMAKE_CURRENT_SOURCE_DIR}/engine/tests/recomp_corpus32/dll32_corpus.c"
                        -o "${_dll_obj}"
                DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/engine/tests/recomp_corpus32/dll32_corpus.c"
                COMMENT "M1 corpus32: dll32_corpus.c" VERBATIM)
            add_custom_command(
                OUTPUT "${_cdll}" "${_cdir}/corpus32_dll.lib"
                COMMAND "${OBS_CORPUS_LLD_LINK}" -nologo -dll "-out:${_cdll}" -entry:dll_entry@12
                        -base:0x10000000 -nodefaultlib
                        "-def:${CMAKE_CURRENT_SOURCE_DIR}/engine/tests/recomp_corpus32/corpus32_dll.def"
                        "-implib:${_cdir}/corpus32_dll.lib" "${_dll_obj}"
                DEPENDS "${_dll_obj}"
                        "${CMAKE_CURRENT_SOURCE_DIR}/engine/tests/recomp_corpus32/corpus32_dll.def"
                COMMENT "M1 corpus32: linking corpus32_dll.dll" VERBATIM)

            set(_flags_int32 -mno-sse -mno-sse2 -fno-vectorize -fno-slp-vectorize)
            set(_flags_x87 -mno-sse -mno-sse2 -mfpmath=387 -fno-vectorize -fno-slp-vectorize)
            set(_flags_sse32 -msse2)
            set(_flags_edge32 -mno-sse -mno-sse2 -mfpmath=387)
            set(_flags_string32 -mno-sse -mno-sse2 -fno-vectorize -fno-slp-vectorize)

            set(_objs)
            foreach(_u int32 x87 sse32 string32 edge32)
                set(_src "${CMAKE_CURRENT_SOURCE_DIR}/engine/tests/recomp_corpus32/${_u}_corpus.c")
                set(_obj "${_cdir}/${_u}_corpus.obj")
                add_custom_command(
                    OUTPUT "${_obj}"
                    COMMAND "${OBS_CORPUS_CLANG}" ${_ccommon} ${_flags_${_u}} -c "${_src}" -o "${_obj}"
                    DEPENDS "${_src}"
                    COMMENT "M1 corpus32: ${_u}_corpus.c" VERBATIM)
                list(APPEND _objs "${_obj}")
            endforeach()

            add_custom_command(
                OUTPUT "${_cexe}"
                COMMAND "${OBS_CORPUS_LLD_LINK}" -nologo "-out:${_cexe}" -entry:corpus_entry
                        -subsystem:console -base:0x00400000 -nodefaultlib ${_objs}
                        "${_cdir}/corpus32_dll.lib"
                DEPENDS ${_objs} "${_cdir}/corpus32_dll.lib"
                COMMENT "M1 corpus32: linking corpus32.exe" VERBATIM)

            add_custom_target(obs_recomp_corpus32 DEPENDS "${_cexe}" "${_cdll}")
            add_dependencies(recomp32_llvm_test obs_recomp_corpus32)
            target_compile_definitions(recomp32_llvm_test PRIVATE
                "OPENBROS_RECOMP_CORPUS32_EXE=\"${_cexe}\""
                "OPENBROS_RECOMP_CORPUS32_DLL=\"${_cdll}\"")
        elseif(OPENBROS_REQUIRE_RECOMP_CORPUS)
            message(FATAL_ERROR "M1 corpus32 requires clang-18 and lld-link-18")
        endif()
    endif()
endif()
