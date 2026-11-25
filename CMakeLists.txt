cmake_minimum_required(VERSION 3.25)
project(ScarlettHLE VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS ON) # Enables gnu++23
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Generate clean-room Linux shim headers in build/win32_shims so any existing
# file with #include <windows.h> resolves to scarlett/win32_compat.hpp automatically
set(SHIM_DIR "${CMAKE_BINARY_DIR}/win32_shims")
file(MAKE_DIRECTORY "${SHIM_DIR}/wrl")
foreach(HDR windows.h winternl.h memoryapi.h unknwn.h mmdeviceapi.h dbghelp.h xinput.h xaudio2.h)
    file(WRITE "${SHIM_DIR}/${HDR}" "#pragma once\n#include \"scarlett/win32_compat.hpp\"\n")
endforeach()

if(NOT MSVC)
    add_compile_options(
        -Wall
        -Wextra
        -Werror
        -Wno-unknown-pragmas
        -Wno-unused-parameter
        -O3
        -march=native
        -fPIC
        -pthread
        -include "${CMAKE_CURRENT_SOURCE_DIR}/include/scarlett/win32_compat.hpp"
    )
endif()

# -----------------------------------------------------------------------------
# 1. scarlett_core Static Library
# -----------------------------------------------------------------------------
add_library(scarlett_core STATIC
    src/loader/pe_mapper.cpp
    src/vmem/unified_memory_linux.cpp
    src/xstorage/virtual_volume_router.cpp
    src/xstorage/xstorage_queue.cpp
    src/diag/thunk_tracer.cpp
    src/kernelx/kernelx_mvp.cpp
    src/kernelx/sync_primitives.cpp
    src/kernelx/registry_spoof.cpp
    src/kernelx/topology.cpp
    src/kernelx/memory_tracker.cpp
    src/kernelx/plm_lifecycle.cpp
    src/kernelx/master_export_table_final_v5.cpp
    src/xgr/xtaskqueue.cpp
    src/xgr/gameinput_hle.cpp
    src/xgr/security.cpp
    src/xgr/gamesave.cpp
    src/xgr/gamesave_transaction.cpp
    src/xgr/spatial_audio.cpp
    src/xgr/acp_audio_hle.cpp
    src/xgr/lifecycle.cpp
    src/xgr/networking.cpp
    src/xgr/session.cpp
    src/xgr/media_decoder.cpp
    src/xgr/token_broker.cpp
)
target_include_directories(scarlett_core PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${SHIM_DIR}"
)
target_link_libraries(scarlett_core PUBLIC pthread dl)

# -----------------------------------------------------------------------------
# 2. scarlett_gx12 Static Library
# -----------------------------------------------------------------------------
add_library(scarlett_gx12 STATIC
    src/gx12/rdna2_detiler.cpp
    src/shader_lifter/xs2_lifter.cpp
    src/shader_lifter/rdna2_ssa_compiler.cpp
    src/shader_lifter/rdna2_cfg_bvh_lifter.cpp
)
target_include_directories(scarlett_gx12 PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${SHIM_DIR}"
)
target_link_libraries(scarlett_gx12 PUBLIC scarlett_core)

# -----------------------------------------------------------------------------
# 3. scarlett_boot Executable (Single main() in src/boot/launcher.cpp)
# -----------------------------------------------------------------------------
add_executable(scarlett_boot
    src/boot/launcher.cpp
)
target_link_libraries(scarlett_boot PRIVATE scarlett_gx12)

# -----------------------------------------------------------------------------
# 4. test_master_boot Executable
# -----------------------------------------------------------------------------
add_executable(test_master_boot
    tests/test_master_boot.cpp
)
target_link_libraries(test_master_boot PRIVATE scarlett_gx12)