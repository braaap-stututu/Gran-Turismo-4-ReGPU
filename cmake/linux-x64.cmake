# The 64-bit gt4pc.exe built on Linux (linux/build.sh, docs/GAME-BUILD.md): clang-cl and lld-link for
# x86_64-pc-windows-msvc, as build64.cmd on Windows, against the MSVC CRT and Windows SDK that `xwin splat` made.
#
#   cmake -S . -B build/linux -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_TOOLCHAIN_FILE=cmake/linux-x64.cmake
#
# LLVM: tools/llvm/bin (or GT4_LLVM), the same release the game library is built with (tools/host_toolchain.py).
# Windows SDK: tools/winsdk (or GT4_WINSDK).
set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_VERSION 10.0)
set(CMAKE_SYSTEM_PROCESSOR AMD64)

# (a toolchain file is read again for each try_compile, in another folder: the paths are made absolute here)
get_filename_component(_root "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
if(DEFINED ENV{GT4_LLVM} AND NOT "$ENV{GT4_LLVM}" STREQUAL "")
    set(_llvm "$ENV{GT4_LLVM}")
else()
    set(_llvm "${_root}/tools/llvm/bin")
endif()
if(DEFINED ENV{GT4_WINSDK} AND NOT "$ENV{GT4_WINSDK}" STREQUAL "")
    set(_sdk "$ENV{GT4_WINSDK}")
else()
    set(_sdk "${_root}/tools/winsdk")
endif()
foreach(_need "${_llvm}/clang-cl" "${_llvm}/lld-link" "${_sdk}/crt/include" "${_sdk}/sdk/lib/um/x86_64")
    if(NOT EXISTS "${_need}")
        message(FATAL_ERROR "${_need} is missing: linux/build.sh setup fetches LLVM and the Windows SDK")
    endif()
endforeach()

set(CMAKE_C_COMPILER "${_llvm}/clang-cl")
set(CMAKE_CXX_COMPILER "${_llvm}/clang-cl")
set(CMAKE_RC_COMPILER "${_llvm}/llvm-rc")
set(CMAKE_LINKER "${_llvm}/lld-link")
set(CMAKE_AR "${_llvm}/llvm-lib")
set(CMAKE_MT "${_llvm}/llvm-mt")
set(CMAKE_C_COMPILER_TARGET x86_64-pc-windows-msvc)
set(CMAKE_CXX_COMPILER_TARGET x86_64-pc-windows-msvc)

# /imsvc: the SDK's and MSVC's headers as clang-cl takes them from INCLUDE on Windows, after its own
set(_inc "/imsvc ${_sdk}/crt/include /imsvc ${_sdk}/sdk/include/ucrt /imsvc ${_sdk}/sdk/include/um /imsvc ${_sdk}/sdk/include/shared /imsvc ${_sdk}/sdk/include/winrt")
set(CMAKE_C_FLAGS_INIT "${_inc}")
set(CMAKE_CXX_FLAGS_INIT "${_inc}")
set(CMAKE_RC_FLAGS_INIT "-I${_sdk}/sdk/include/um -I${_sdk}/sdk/include/shared")
set(_lib "/libpath:${_sdk}/crt/lib/x86_64 /libpath:${_sdk}/sdk/lib/um/x86_64 /libpath:${_sdk}/sdk/lib/ucrt/x86_64")
set(CMAKE_EXE_LINKER_FLAGS_INIT "${_lib}")
set(CMAKE_SHARED_LINKER_FLAGS_INIT "${_lib}")
set(CMAKE_MODULE_LINKER_FLAGS_INIT "${_lib}")

# libchdr's LzmaDecOpt.asm needs MASM (ml64), which Linux lacks: its C decoder instead (the same output)
set(WITH_LZMA_ASM OFF CACHE BOOL "libchdr: LZMA decoder in assembly (MASM)")

set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
