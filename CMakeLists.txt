cmake_minimum_required(VERSION 3.25)
project(ScarlettHLE VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS ON) # Enable GNU C++ extensions (gnu++23)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# -----------------------------------------------------------------------------
# 1. Dynamic Win32/GDK Header Shim Generation
# -----------------------------------------------------------------------------
set(SHIM_DIR "${CMAKE_BINARY_DIR}/win32_shims")
file(MAKE_DIRECTORY "${SHIM_DIR}/wrl")

set(COMPAT_HEADERS
    windows.h
    winternl.h
    memoryapi.h
    unknwn.h
    mmdeviceapi.h
    dbghelp.h
    xinput.h
    xaudio2.h
)

foreach(HDR ${COMPAT_HEADERS})
    file(WRITE "${SHIM_DIR}/${HDR}" 
        "#pragma once\n"
        "#include \"scarlett/win32_compat.hpp\"\n"
    )
endforeach()

set(D3D_HEADERS
    d3d12.h
    dxgi1_6.h
    wrl/client.h
)

foreach(D3DHDR ${D3D_HEADERS})
    file(WRITE "${SHIM_DIR}/${D3DHDR}" 
        "#pragma once\n"
        "#include \"scarlett/d3d12_compat.hpp\"\n"
    )
endforeach()

# -----------------------------------------------------------------------------
# 2. Strict Compiler & CachyOS Native Optimization Flags
# -----------------------------------------------------------------------------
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
# 3. Target Definition: Consolidated scarlett_runtime Static Library
# -----------------------------------------------------------------------------
add_library(scarlett_runtime STATIC
    # System Runtime & Loader
    src/loader/pe_mapper.cpp
    src/loader/seh_translator.cpp
    src/loader/tls_orchestrator.cpp
    src/vmem/unified_memory_linux.cpp
    src/xstorage/virtual_volume_router.cpp
    src/xstorage/xstorage_queue.cpp
    
    # Diagnostics & Synchronization
    src/diag/thunk_tracer_v2.cpp
    src/diag/cache_sync.cpp
    src/diag/crash_handler.cpp
    src/diag/guard_page_recovery.cpp
    
    # KernelX Shim
    src/kernelx/kernelx_mvp.cpp
    src/kernelx/sync_primitives.cpp
    src/kernelx/registry_spoof.cpp
    src/kernelx/topology.cpp
    src/kernelx/memory_tracker.cpp
    src/kernelx/plm_lifecycle.cpp
    src/kernelx/master_export_table_final_v5.cpp
    
    # Graphics & Shaders (D3D12.X -> Standard D3D12 / Vulkan)
    src/gx12/gx12_device.cpp
    src/gx12/d3d12x_vtable.cpp
    src/gx12/d3d12x_pso_routing.cpp
    src/gx12/gx12_queue.cpp
    src/gx12/gx12_display.cpp
    src/gx12/gx12_mecs_bypass.cpp
    src/gx12/gx12_indirect_patcher.cpp
    src/gx12/rdna2_descriptor.cpp
    src/gx12/rdna2_detiler.cpp
    src/shader_lifter/xs2_lifter.cpp
    src/shader_lifter/rdna2_ssa_compiler.cpp
    src/shader_lifter/rdna2_cfg_bvh_lifter.cpp
    
    # GDK Async & Storage Engines (XGR)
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

target_include_directories(scarlett_runtime PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${SHIM_DIR}"
)
target_link_libraries(scarlett_runtime PUBLIC pthread dl)

# -----------------------------------------------------------------------------
# 4. Target Definition: scarlett_boot Executable (Launcher)
# -----------------------------------------------------------------------------
add_executable(scarlett_boot
    src/boot/launcher.cpp
)
target_link_libraries(scarlett_boot PRIVATE scarlett_runtime)

# -----------------------------------------------------------------------------
# 5. Target Definition: test_master_boot Executable
# -----------------------------------------------------------------------------
add_executable(test_master_boot
    tests/test_master_boot.cpp
)
target_link_libraries(test_master_boot PRIVATE scarlett_runtime)