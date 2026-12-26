# libmain.so: the BOTWRecompAndroid runtime for Android, with the
# Vulkan backend and the ImGui UI. The game code is not in it: botwgame.so, generated with gen.py --dyn-base and built
# from the player's own game files, is loaded at run time (docs/las/ANDROID-PORT.md).
cmake_minimum_required(VERSION 3.22)
project(botwrecompandroid C CXX ASM)

set(R ${CMAKE_CURRENT_SOURCE_DIR}/../../../../../..)   # the repository
get_filename_component(R ${R} ABSOLUTE)
set(DEPS ${R}/android/deps/out)                        # android/deps/build_deps.sh
if(NOT EXISTS ${DEPS}/lib/libSDL3.so)
    message(FATAL_ERROR "run android/deps/build_deps.sh first")
endif()
if(NOT BOTW_GEN_DIR)
    message(FATAL_ERROR "BOTW_GEN_DIR (the Gradle build's generated files: smaa_hlsl.inc) is not set")
endif()

include(${R}/android/gamelib_id.cmake)  # (GAMELIB_ID: the same as botwgame.so's, android/gamelib)
message(STATUS "GAMELIB_ID ${GAMELIB_ID}")

add_subdirectory(${R}/third_party/libadrenotools ${CMAKE_BINARY_DIR}/adrenotools)
# Qualcomm's custom drivers (891.x) on Android 15: an API 36 Binder symbol they import, defined in the driver's namespace
# (android/common/adreno_binder_compat.c; -z global so the driver's libraries find it, with a version script so
# linkernsbypass's android_get_exported_namespace data symbol is kept local and doesn't shadow bionic on Android 11, #790)
target_sources(hook_impl PRIVATE ${R}/android/common/adreno_binder_compat.c)
target_link_options(hook_impl PRIVATE -z global -Wl,--version-script=${R}/android/common/hook_impl.map)

add_library(SDL3 SHARED IMPORTED)
set_target_properties(SDL3 PROPERTIES IMPORTED_LOCATION ${DEPS}/lib/libSDL3.so)
add_library(shaderc_shared SHARED IMPORTED)
set_target_properties(shaderc_shared PROPERTIES IMPORTED_LOCATION ${DEPS}/lib/libshaderc_shared.so)

file(GLOB RT_SRC CONFIGURE_DEPENDS ${R}/runtime/*.c ${R}/runtime/hle/*.c ${R}/runtime/services/*.c ${R}/runtime/nvn/*.c
     ${R}/runtime/nvn/maxwell/*.c)
# FFmpeg (android/deps/build_ffmpeg.sh): the game's movies and the start screen's background; without it, neither
set(HAVE_FFMPEG FALSE)
if(EXISTS ${DEPS}/lib/libavformat.so)
    set(HAVE_FFMPEG TRUE)
    foreach(l avcodec avformat avutil swscale)
        add_library(${l} SHARED IMPORTED)
        set_target_properties(${l} PROPERTIES IMPORTED_LOCATION ${DEPS}/lib/lib${l}.so)
    endforeach()
else()
    list(REMOVE_ITEM RT_SRC ${R}/runtime/hle/movie.c)
endif()
file(GLOB VK_SRC CONFIGURE_DEPENDS ${R}/runtime/nvn/vulkan/*.c ${R}/runtime/nvn/vulkan/*.cpp)
# Frame generation (Lossless Scaling's LSFG, runtime/nvn/vulkan/lsfg, GPL-3.0-or-later: an APK built with it is
# GPL-3.0-or-later as a whole - NOTICE.md). -DBOTW_LSFG=OFF (Gradle -PbotwLsfg=false): left out, a stub in its place.
option(BOTW_LSFG "Lossless Scaling frame generation (GPL-3.0-or-later)" ON)
if(BOTW_LSFG)
    file(GLOB LSFG_SRC CONFIGURE_DEPENDS ${R}/runtime/nvn/vulkan/lsfg/*.c)
    list(APPEND VK_SRC ${LSFG_SRC})
else()
    list(APPEND VK_SRC ${R}/runtime/nvn/vulkan/nolsfg/lsfg_stub.c)
endif()
file(GLOB UI_SRC CONFIGURE_DEPENDS ${R}/runtime/ui/*.mm)
set(IMGUI ${R}/third_party/imgui)
set(IMGUI_SRC ${IMGUI}/imgui.cpp ${IMGUI}/imgui_draw.cpp ${IMGUI}/imgui_tables.cpp ${IMGUI}/imgui_widgets.cpp
    ${IMGUI}/backends/imgui_impl_sdl3.cpp ${IMGUI}/backends/imgui_impl_vulkan.cpp)

# BCML mods (.bnp, 7z archives: runtime/bnp_7z.c): the LZMA SDK's 7z reader (third_party/lzma, public domain)
set(LZMA ${R}/third_party/lzma)
set(LZMA_SRC ${LZMA}/7zAlloc.c ${LZMA}/7zArcIn.c ${LZMA}/7zBuf.c ${LZMA}/7zCrc.c ${LZMA}/7zCrcOpt.c ${LZMA}/7zDec.c
    ${LZMA}/7zFile.c ${LZMA}/7zStream.c ${LZMA}/Bcj2.c ${LZMA}/Bra.c ${LZMA}/Bra86.c ${LZMA}/BraIA64.c ${LZMA}/CpuArch.c
    ${LZMA}/Delta.c ${LZMA}/Lzma2Dec.c ${LZMA}/LzmaDec.c)
set_source_files_properties(${R}/runtime/bnp_7z.c PROPERTIES INCLUDE_DIRECTORIES ${LZMA})

# LZ4 v1.10.0 (BSD-2-Clause): fast block codec for astc_cache.pack (runtime/nvn/vulkan/astc_pack.c)
set(LZ4_DIR ${R}/third_party/lz4)
set(LZ4_SRC ${LZ4_DIR}/lz4.c)

add_library(coop_opus STATIC IMPORTED)
set_target_properties(coop_opus PROPERTIES IMPORTED_LOCATION "${DEPS}/lib/libopus.a")
add_library(main SHARED ${R}/runtime/platform/android_voice_opus.c ${RT_SRC} ${R}/runtime/platform/android.c ${VK_SRC} ${UI_SRC} ${IMGUI_SRC}
            ${DEPS}/volk/volk.c ${R}/android/common/guest_window.c ${R}/runtime/native_gate.S ${LZMA_SRC} ${LZ4_SRC})
# the UI sources are plain C++ apart from __APPLE__ blocks (compiled as C++ on Android)
set_source_files_properties(${UI_SRC} PROPERTIES LANGUAGE CXX COMPILE_OPTIONS "-xc++")
set_source_files_properties(${R}/runtime/gamelib.c PROPERTIES COMPILE_DEFINITIONS "GAMELIB_ID=\"${GAMELIB_ID}\"")
set_source_files_properties(${R}/runtime/gamebuild.c PROPERTIES COMPILE_DEFINITIONS "GAMELIB_ID=\"${GAMELIB_ID}\"")
# the benchmark's report names the commit this build came from (asked on every build, benchmark_commit.cmake)
add_custom_target(benchmark_commit BYPRODUCTS ${CMAKE_BINARY_DIR}/benchmark/benchmark_commit.h
    COMMAND ${CMAKE_COMMAND} -DR=${R} -DOUT=${CMAKE_BINARY_DIR}/benchmark/benchmark_commit.h -P ${CMAKE_CURRENT_LIST_DIR}/benchmark_commit.cmake VERBATIM)
add_dependencies(main benchmark_commit)
target_include_directories(main PRIVATE ${CMAKE_BINARY_DIR}/benchmark)

target_include_directories(main PRIVATE ${R}/runtime ${R}/runtime/nvn ${IMGUI} ${IMGUI}/backends ${DEPS}/include
                           ${DEPS}/volk ${BOTW_GEN_DIR} ${R}/third_party/smaa/Textures ${R}/third_party/lz4 ${R}/android/common)
target_compile_definitions(main PRIVATE
    VK_NO_PROTOTYPES VK_USE_PLATFORM_ANDROID_KHR IMGUI_IMPL_VULKAN_USE_VOLK   # Vulkan from the loaded driver (volk)
    VMA_STATIC_VULKAN_FUNCTIONS=0 VMA_DYNAMIC_VULKAN_FUNCTIONS=1)
if(HAVE_FFMPEG)
    target_link_libraries(main PRIVATE avcodec avformat avutil swscale)
else()
    target_compile_definitions(main PRIVATE LARECOMP_NO_FFMPEG)
endif()
# -O2 -g whatever the Gradle build type (the Android runtime optimization flags): a debug build left the runtime at -O0, about half of the
# game thread's time
target_compile_options(main PRIVATE -O2 -g -fno-strict-aliasing -Wall -Wno-unused-function -Wno-format  # (as on Linux: %llx for uint64_t)
    $<$<COMPILE_LANGUAGE:CXX>:-std=c++17>)
target_link_libraries(main PRIVATE SDL3 shaderc_shared adrenotools coop_opus android log dl m)
# libs2nsr.so: S2NSR / S2NFG's NPU helper (android/s2nsr), loaded only in the app's :npu process (S2nsrService), the one
# program that opens Qualcomm's QNN runtime; the game talks to it over a socket. Only with the SDK (its headers):
# -DQNN_SDK_ROOT (Gradle -PbotwQnn)
if(QNN_SDK_ROOT)
    if(NOT EXISTS "${QNN_SDK_ROOT}/include/QNN/QnnInterface.h")
        message(FATAL_ERROR "QNN_SDK_ROOT=${QNN_SDK_ROOT} has no include/QNN/QnnInterface.h")
    endif()
    add_library(s2nsr SHARED ${R}/android/s2nsr/s2nsr_helper.c)
    target_include_directories(s2nsr PRIVATE "${QNN_SDK_ROOT}/include/QNN" ${R}/runtime/nvn/vulkan)
    target_compile_options(s2nsr PRIVATE -O2 -g -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers)
    target_link_options(s2nsr PRIVATE -Wl,--no-undefined)
    target_link_libraries(s2nsr PRIVATE log dl m)
endif()
# (runtime/hle.h, ipc.h, main.c: tables in named sections found through __start_ / __stop_ symbols)
target_link_options(main PRIVATE -Wl,-z,nostart-stop-gc)
