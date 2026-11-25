cmake_minimum_required(VERSION 3.25)
project(ScarlettHLE VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Force Clang or GCC with native optimization flags on CachyOS
if(NOT MSVC)
    add_compile_options(-Wall -Wextra -Werror -O3 -march=native -fPIC -pthread)
endif()

# -----------------------------------------------------------------------------
# 1. scarlett_core Static Library (System runtime, loader, VFS, and diag)
# -----------------------------------------------------------------------------
add_library(scarlett_core STATIC
    src/loader/pe_mapper.cpp
    src/loader/seh_translator.cpp
    src/loader/tls_orchestrator.cpp
    src/vmem/unified_memory_linux.cpp
    src/xstorage/virtual_volume_router.cpp
    src/xstorage/xstorage_queue.cpp
    src/diag/thunk_tracer_v2.cpp
    src/diag/crash_handler.cpp
    src/diag/guard_page_recovery.cpp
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
)
target_include_directories(scarlett_core PUBLIC include)
target_link_libraries(scarlett_core PRIVATE pthread dl)

# -----------------------------------------------------------------------------
# 2. scarlett_gx12 Static Library (Graphics and lifted RDNA2 pipeline)
# -----------------------------------------------------------------------------
add_library(scarlett_gx12 STATIC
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
)
target_include_directories(scarlett_gx12 PUBLIC include)
target_link_libraries(scarlett_gx12 PUBLIC scarlett_core)

# -----------------------------------------------------------------------------
# 3. scarlett_boot Executable (HLE launcher)
# -----------------------------------------------------------------------------
add_executable(scarlett_boot
    src/boot/main.cpp
    src/boot/launcher.cpp
)
target_link_libraries(scarlett_boot PRIVATE scarlett_gx12)

# -----------------------------------------------------------------------------
# 4. test_master_boot Executable (System integration test verification)
# -----------------------------------------------------------------------------
add_executable(test_master_boot
    tests/test_master_boot.cpp
)
target_link_libraries(test_master_boot PRIVATE scarlett_gx12)