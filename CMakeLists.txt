cmake_minimum_required(VERSION 3.25)
project(ScarlettHLE VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Configure compiler flags targeting fast, AVX2-accelerated native execution
if(MSVC)
    add_compile_options(/W4 /WX /permissive- /Zc:__cplusplus /arch:AVX2 /EHsc /O2 /Oi /Gy)
    add_link_options(/DYNAMICBASE /HIGHENTROPYVA /OPT:REF /OPT:ICF)
endif()

# Find host DirectX12 components
find_package(DirectX12 REQUIRED)

add_executable(scarlett_boot
    # Core Bootstrapper & PE Loader
    src/boot/launcher.cpp
    src/loader/pe_mapper.cpp
    src/loader/seh_translator.cpp
    src/loader/tls_orchestrator.cpp
    src/diag/thunk_tracer.cpp
    src/diag/crash_handler.cpp
    src/diag/guard_page_recovery.cpp

    # KernelX & System Identity
    src/kernelx/kernelx_mvp.cpp
    src/kernelx/sync_primitives.cpp
    src/kernelx/registry_spoof.cpp
    src/kernelx/topology.cpp
    src/kernelx/memory_tracker.cpp
    src/kernelx/plm_lifecycle.cpp
    src/kernelx/master_export_table_complete.cpp

    # Unified Memory & Virtual File System
    src/vmem/unified_memory_win32.cpp
    src/xstorage/virtual_volume_router.cpp
    src/xstorage/xstorage_queue.cpp

    # Monolithic Graphics & Shader Translation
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

    # XGR (Xbox Game Runtime) Modules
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
)

target_include_directories(scarlett_boot PRIVATE include)

# Link native host system libraries
target_link_libraries(scarlett_boot PRIVATE 
    mincore.lib 
    d3d12.lib 
    dxgi.lib 
    dbghelp.lib 
    xinput.lib
)