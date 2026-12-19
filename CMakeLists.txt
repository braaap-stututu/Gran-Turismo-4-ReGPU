cmake_minimum_required(VERSION 3.25)
# The version: gt4pc.exe's version resource (src/gt4pc.rc.in), which the launcher's updater reads.
project(gt4pc VERSION 0.8.1 LANGUAGES C CXX RC)

# 32-bit x86 on purpose: the decompiled game code assumes 4-byte pointers in its structs and in the
# data it loads (docs/ARCHITECTURE.md, "Why 32-bit"). Configure through build.cmd, which sets up an
# x86 MSVC environment and clang-cl.
if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    # clang-cl is the target compiler: the decompiled sources lean on GCC extensions MSVC lacks.
    # MSVC builds the host layer for now.
    message(WARNING "Building with ${CMAKE_CXX_COMPILER_ID}; install Visual Studio's C++ Clang tools for clang-cl")
endif()
# The 64-bit build (build64.cmd, docs/X64.md): 64-bit code throughout, the game side keeping its 4-byte
# pointers: what it can see stays below 2 GB (src/hal/low_memory.cpp), the host's own memory goes anywhere.
if(CMAKE_SIZEOF_VOID_P EQUAL 8)
    set(GT4_X64 ON)
    set(GT4_ADDRESSES /LARGEADDRESSAWARE /HIGHENTROPYVA)
    set(GT4_SYM "")
    set(GT4_LINK_EXTRA /errorlimit:0)
    set(GT4_VU1_TARGET --target=x86_64-pc-windows-msvc)
else()
    set(GT4_X64 OFF)
    set(GT4_ADDRESSES /LARGEADDRESSAWARE /SAFESEH:NO)
    set(GT4_SYM "_")
    set(GT4_VU1_TARGET --target=i686-pc-windows-msvc -m32)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

include(FetchContent)
set(CMAKE_POLICY_VERSION_MINIMUM 3.5) # zlib's own CMakeLists predates CMake 4
set(ZLIB_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
FetchContent_Declare(zlib
    URL https://github.com/madler/zlib/releases/download/v1.3.1/zlib-1.3.1.tar.gz
    URL_HASH SHA256=9a93b2b7dfdac77ceba5a558a580e74667dd6fede4585b91eefb60f03b72df23)
FetchContent_MakeAvailable(zlib)
# CHD disc images (src/disc/chd_image.cpp): libchdr, BSD-3-Clause, pinned to one commit
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(CHDR_WANT_TESTS OFF CACHE BOOL "" FORCE)
set(INSTALL_STATIC_LIBS OFF CACHE BOOL "" FORCE)
FetchContent_Declare(libchdr
    URL https://github.com/rtissera/libchdr/archive/72db197125ab29f1ef3bec4066884ec0e10851c8.tar.gz
    URL_HASH SHA256=e4978b4701cba7e429789c8db51af32c8b0032f85f51c140def49556eafd867d)
FetchContent_MakeAvailable(libchdr)

# Embed the GS shader with the same lighting code the CPU checker uses.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${CMAKE_SOURCE_DIR}/src/host/renderer/gs.hlsl" "${CMAKE_SOURCE_DIR}/src/native/shape_math.inl")
file(READ "${CMAKE_SOURCE_DIR}/src/host/renderer/gs.hlsl" GT4_SHADER)
file(READ "${CMAKE_SOURCE_DIR}/src/native/shape_math.inl" GT4_SHAPE_MATH)
string(REPLACE [=[#include "native/shape_math.inl"]=] "${GT4_SHAPE_MATH}" GT4_SHADER "${GT4_SHADER}")
# Keep each literal below MSVC's 16 KiB limit.
string(LENGTH "${GT4_SHADER}" GT4_SHADER_LENGTH)
math(EXPR GT4_SHADER_LAST "${GT4_SHADER_LENGTH} - 1")
set(GT4_SHADER_HEADER "")
foreach(OFFSET RANGE 0 ${GT4_SHADER_LAST} 12000)
    string(SUBSTRING "${GT4_SHADER}" ${OFFSET} 12000 CHUNK)
    string(APPEND GT4_SHADER_HEADER "R\"GS(${CHUNK})GS\"\n")
endforeach()
file(CONFIGURE OUTPUT "${CMAKE_BINARY_DIR}/gen/gs_shader_text.h" CONTENT "${GT4_SHADER_HEADER}" @ONLY)
include_directories("${CMAKE_BINARY_DIR}/gen")
file(GLOB_RECURSE GT4_SOURCES CONFIGURE_DEPENDS src/native/*.cpp src/native/*.h src/host/*.cpp src/host/*.h src/disc/*.cpp src/disc/*.h src/hal/*.cpp src/hal/*.h src/main.cpp)
# The game code (docs/GAME-BUILD.md): tools/port_link.py writes build/game/gt4game.lib and the
# link options it needs (name redirections). Without it gt4pc builds without the game.
set(GT4_GAME_LIB "${CMAKE_SOURCE_DIR}/build/game/gt4game.lib")
if(NOT EXISTS "${GT4_GAME_LIB}")
    list(FILTER GT4_SOURCES EXCLUDE REGEX "src/hal/game\\.cpp$")
endif()
# The translated VU1 microcode (src/hal/vu1_gen.cpp, the VU1 thread's hot path) is built by the
# repository's clang-cl (tools/llvm) when MSVC builds the rest: MSVC keeps its huge functions'
# values in memory (GT4_VU1_CLANG=OFF: MSVC for it too). The object is MSVC ABI, linked as is.
set(GT4_CLANG_CL "${CMAKE_SOURCE_DIR}/tools/llvm/bin/clang-cl.exe")
set(GT4_VU1_CLANG_DEFAULT OFF)
if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang" AND EXISTS "${GT4_CLANG_CL}")
    set(GT4_VU1_CLANG_DEFAULT ON)
endif()
# vu1_gen.cpp is the translator's output (tools/vu1_translate.py), vu1_fast.cpp the one built: the same without
# the waits and flag results that can't matter (tools/vu1_optimize.py, run it after the translator)
list(FILTER GT4_SOURCES EXCLUDE REGEX "src/hal/vu1_gen\\.cpp$")
set(GT4_ARCH "SSE2" CACHE STRING "MSVC /arch for the host code (SSE2, AVX2)")
option(GT4_VU1_CLANG "Build src/hal/vu1_fast.cpp with tools/llvm clang-cl" ${GT4_VU1_CLANG_DEFAULT})
set(GT4_EXTRA_OBJECTS)
if(GT4_VU1_CLANG)
    list(FILTER GT4_SOURCES EXCLUDE REGEX "src/hal/vu1_fast\.cpp$")
    set(GT4_VU1_OBJ "${CMAKE_BINARY_DIR}/vu1_gen_clang.obj")
    add_custom_command(OUTPUT "${GT4_VU1_OBJ}"
        COMMAND "${GT4_CLANG_CL}" ${GT4_VU1_TARGET} -msse4.1 -fno-strict-aliasing
                /O2 /EHsc -std:c++20 /MT /DNDEBUG /DWIN32 /D_WINDOWS -DNOMINMAX -DUNICODE -D_UNICODE
                -DWIN32_LEAN_AND_MEAN -D_CRT_SECURE_NO_WARNINGS "-I${CMAKE_SOURCE_DIR}/src"
                /c "${CMAKE_SOURCE_DIR}/src/hal/vu1_fast.cpp" "/Fo${GT4_VU1_OBJ}"
        DEPENDS "${CMAKE_SOURCE_DIR}/src/hal/vu1_fast.cpp" "${CMAKE_SOURCE_DIR}/src/hal/vu1_rt.h"
        COMMENT "clang-cl vu1_fast.cpp" VERBATIM)
    set_source_files_properties("${GT4_VU1_OBJ}" PROPERTIES EXTERNAL_OBJECT TRUE GENERATED TRUE)
    list(APPEND GT4_EXTRA_OBJECTS "${GT4_VU1_OBJ}")
endif()
configure_file(src/gt4pc.rc.in "${CMAKE_BINARY_DIR}/gt4pc.rc" @ONLY)
add_executable(gt4pc ${GT4_SOURCES} ${GT4_EXTRA_OBJECTS} "${CMAKE_BINARY_DIR}/gt4pc.rc")
target_include_directories(gt4pc PRIVATE src src/host "${zlib_SOURCE_DIR}" "${zlib_BINARY_DIR}" third_party/openxr/include)
target_compile_definitions(gt4pc PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS UNICODE _UNICODE GT4PC_VERSION="${PROJECT_VERSION}")
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    target_compile_options(gt4pc PRIVATE -msse4.1 -fno-strict-aliasing)
else()
    target_compile_options(gt4pc PRIVATE /arch:${GT4_ARCH} /utf-8 /Zc:preprocessor)
endif()
target_link_libraries(gt4pc PRIVATE zlibstatic chdr-static d3d12 dxgi d3dcompiler dwrite bcrypt winmm onecore dinput8 dxguid windowscodecs ole32 mfplat mfreadwrite mfuuid ws2_32)
# Whole-program and profile-guided optimisation of the host code (MSVC only; link with MSVC's link.exe, not lld-link:
# configure a build folder of its own with -DCMAKE_LINKER=link.exe). GT4_PGO: off; ltcg (/GL + /LTCG); gen (instrumented:
# run it, then exit normally, which writes gt4pc!N.pgc beside the .pgd); use (built with GT4_PGO_PGD and its .pgc files).
# The FM3 projects measured +3-6% (ReGPU) and +5-13% (Godot) from it.
set(GT4_PGO "off" CACHE STRING "Host code whole-program / profile-guided optimisation: off, ltcg, gen, use")
set_property(CACHE GT4_PGO PROPERTY STRINGS off ltcg gen use)
set(GT4_PGO_PGD "${CMAKE_BINARY_DIR}/gt4pc.pgd" CACHE FILEPATH "The PGO database (GT4_PGO=gen writes it, use reads it)")
if(NOT GT4_PGO STREQUAL "off" AND NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    target_compile_options(gt4pc PRIVATE /GL)
    if(GT4_PGO STREQUAL "ltcg")
        target_link_options(gt4pc PRIVATE /LTCG)
    elseif(GT4_PGO STREQUAL "gen")
        target_link_options(gt4pc PRIVATE /LTCG /GENPROFILE:PGD=${GT4_PGO_PGD})
        target_compile_definitions(gt4pc PRIVATE GT4_PGO_GEN=1)
        target_link_libraries(gt4pc PRIVATE pgobootrun)
    elseif(GT4_PGO STREQUAL "use")
        target_link_options(gt4pc PRIVATE /LTCG /USEPROFILE:PGD=${GT4_PGO_PGD})
        set_property(TARGET gt4pc APPEND PROPERTY LINK_DEPENDS "${GT4_PGO_PGD}") # (a new profile links again)
    endif()
endif()
# the bundled text font (Enhancements, PC font: TeX Gyre Adventor, GUST Font License) in fonts beside the exe
add_custom_command(TARGET gt4pc POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/assets/fonts" "$<TARGET_FILE_DIR:gt4pc>/fonts")
# VR (src/host/xr.h): the OpenXR loader (Khronos, 32-bit; loaded at run time, not linked) beside the exe
if(GT4_X64) # the 64-bit loader (bin64) under the same name; the 32-bit build's is bin's
    add_custom_command(TARGET gt4pc POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/third_party/openxr/bin64/openxr_loader.dll" "$<TARGET_FILE_DIR:gt4pc>/openxr_loader.dll")
else()
    add_custom_command(TARGET gt4pc POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/third_party/openxr/bin/openxr_loader.dll" "$<TARGET_FILE_DIR:gt4pc>/openxr_loader.dll")
endif()
# The executable loads at 0x60000000, clear of the PS2 RAM map at 0x00100000-0x3FFFFFFF
# (src/hal/memory.h); the default 0x00400000 would collide with it.
# /FIXED: no relocations, so that Mandatory ASLR (Windows Security, Exploit protection) leaves it there.
target_link_options(gt4pc PRIVATE /SUBSYSTEM:CONSOLE ${GT4_ADDRESSES} /DYNAMICBASE:NO /FIXED /BASE:0x60000000 /MAP)
if(EXISTS "${GT4_GAME_LIB}")
    target_compile_definitions(gt4pc PRIVATE GT4_HAVE_GAME=1)
    # /FORCE:MULTIPLE: some decomp sources also define helpers they inlined (docs/GAME-BUILD.md).
    # The two /INCLUDEs pull in the function table (which references every game function) and
    # the object carrying the name redirections as linker directives (tools/port_link.py).
    target_link_options(gt4pc PRIVATE "/INCLUDE:_gt4_functable" "/INCLUDE:${GT4_SYM}gt4_alternates_anchor" /FORCE:MULTIPLE ${GT4_LINK_EXTRA})
    target_link_libraries(gt4pc PRIVATE "${GT4_GAME_LIB}")
    set_property(TARGET gt4pc APPEND PROPERTY LINK_DEPENDS "${GT4_GAME_LIB}")
endif()

# The Spec II build (docs/SPEC-II-STAGE2.md): the same host and HAL around Spec II's game, translated whole
# from the user's disc by tools/recomp_full.py --hostlib into build/specii/gt4specii_gen.lib (with the
# runtime, src/specii/rt). Not part of the default build: cmake --build build/Release --target gt4pc-specii
set(GT4_SPECII_LIB "${CMAKE_SOURCE_DIR}/build/specii/gt4specii_gen.lib")
set(GT4_SPECII_VU0 "${CMAKE_SOURCE_DIR}/build/specii/vu0_gen_specii.cpp")
if(EXISTS "${GT4_SPECII_LIB}" AND EXISTS "${GT4_SPECII_VU0}")
    file(GLOB_RECURSE GT4_SPECII_SOURCES CONFIGURE_DEPENDS src/native/*.cpp src/native/*.h src/host/*.cpp src/host/*.h src/disc/*.cpp src/disc/*.h src/hal/*.cpp src/hal/*.h src/main.cpp)
    list(FILTER GT4_SPECII_SOURCES EXCLUDE REGEX "src/hal/(game|vu0_gen|vu1_gen)\.cpp$")
    if(GT4_VU1_CLANG)
        list(FILTER GT4_SPECII_SOURCES EXCLUDE REGEX "src/hal/vu1_fast\.cpp$")
    endif()
    add_executable(gt4pc-specii EXCLUDE_FROM_ALL ${GT4_SPECII_SOURCES} src/specii/specii_game.cpp "${GT4_SPECII_VU0}" ${GT4_EXTRA_OBJECTS} "${CMAKE_BINARY_DIR}/gt4pc.rc")
    target_include_directories(gt4pc-specii PRIVATE src src/host "${zlib_SOURCE_DIR}" "${zlib_BINARY_DIR}" third_party/openxr/include)
    target_compile_definitions(gt4pc-specii PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS UNICODE _UNICODE GT4PC_VERSION="${PROJECT_VERSION}" GT4_HAVE_GAME=1 GT4_SPECII=1)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        target_compile_options(gt4pc-specii PRIVATE -msse4.1 -fno-strict-aliasing)
    else()
        target_compile_options(gt4pc-specii PRIVATE /arch:SSE2 /utf-8 /Zc:preprocessor)
    endif()
    target_link_libraries(gt4pc-specii PRIVATE zlibstatic chdr-static d3d12 dxgi d3dcompiler dwrite bcrypt winmm onecore dinput8 dxguid windowscodecs ole32 mfplat mfreadwrite mfuuid "${GT4_SPECII_LIB}")
    target_link_options(gt4pc-specii PRIVATE /SUBSYSTEM:CONSOLE ${GT4_ADDRESSES} /DYNAMICBASE:NO /FIXED /BASE:0x60000000 /MAP "/INCLUDE:_gt4s_functable")
    set_property(TARGET gt4pc-specii APPEND PROPERTY LINK_DEPENDS "${GT4_SPECII_LIB}")
    add_custom_command(TARGET gt4pc-specii POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/assets/fonts" "$<TARGET_FILE_DIR:gt4pc-specii>/fonts")
endif()
