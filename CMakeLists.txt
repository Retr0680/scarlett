cmake_minimum_required(VERSION 3.25)
project(ScarlettHLE VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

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

if(NOT MSVC)
    add_compile_options(
        -Wall
        -Wextra
        -Werror
        -Wno-unknown-pragmas
        -Wno-unused-parameter
        -Wno-format
        -O3
        -march=native
        -fPIC
        -pthread
        -include "${CMAKE_CURRENT_SOURCE_DIR}/include/scarlett/win32_compat.hpp"
    )
endif()

# -----------------------------------------------------------------------------
# Consolidated scarlett_runtime Static Library
# -----------------------------------------------------------------------------
find_package(Vulkan REQUIRED)
find_package(SDL3 REQUIRED)
find_package(ZLIB QUIET)
add_library(scarlett_runtime STATIC
    src/loader/pe_mapper.cpp
    src/pal/linux/unified_memory_linux.cpp
    src/xstorage/virtual_volume_router.cpp
    src/xstorage/xstorage_queue.cpp
    src/diag/thunk_tracer_v2.cpp
    src/diag/cache_sync.cpp
    src/kernelx/kernelx_mvp.cpp
    src/kernelx/sync_primitives.cpp
    src/kernelx/ucrt_win32_hle.cpp
    src/kernelx/registry_spoof.cpp
    src/kernelx/topology.cpp
    src/kernelx/memory_tracker.cpp
    src/kernelx/plm_lifecycle.cpp
    src/kernelx/engine_middleware_hle.cpp
    src/kernelx/master_export_table_final_v5.cpp
    src/xgr/xtaskqueue.cpp
    src/xgr/xuser.cpp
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
    src/gx12/gx12_device.cpp
    src/gx12/pso_cache.cpp
    src/loader/pe_xvc_loader.cpp
    src/cpu/guest_thread_bridge.cpp
    src/gx12/vram_budget.cpp  # <--- Added line
    src/gx12/gx12_display.cpp
    src/gx12/d3d12x_vtable.cpp
    src/gx12/rdna2_descriptor.cpp
    src/gx12/rdna2_detiler.cpp
    src/shader_lifter/xs2_lifter.cpp
    src/shader_lifter/dxil_spirv_compiler.cpp  # <--- Added line
    src/shader_lifter/rdna2_ssa_compiler.cpp
    src/shader_lifter/rdna2_cfg_bvh_lifter.cpp
    src/shader_lifter/xs2_cfg_parser.cpp
    src/shader_lifter/xs2_divergence_emulator.cpp   # <--- Registered compiler emulation unit
)

target_include_directories(scarlett_runtime PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${SHIM_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/vma"  # <--- Added line
)
target_link_libraries(scarlett_runtime PUBLIC pthread dl Vulkan::Vulkan SDL3::SDL3)
if(ZLIB_FOUND)
    target_link_libraries(scarlett_runtime PUBLIC ZLIB::ZLIB)
    target_compile_definitions(scarlett_runtime PUBLIC SCARLETT_HAS_ZLIB=1)
endif()

# -----------------------------------------------------------------------------
# Executables
# -----------------------------------------------------------------------------
add_executable(scarlett_boot
    src/boot/launcher.cpp
)
target_link_libraries(scarlett_boot PRIVATE scarlett_runtime)

add_executable(test_master_boot
    tests/test_master_boot.cpp
)
target_link_libraries(test_master_boot PRIVATE scarlett_runtime)

add_executable(test_scarlett_boot_cli
    tests/test_scarlett_boot_cli.cpp
)
add_dependencies(test_scarlett_boot_cli scarlett_boot)

# -----------------------------------------------------------------------------
# Cross-Compile Genuine Guest PE64 Executable (guest_pe_smoke.exe) via Clang/LLD
# -----------------------------------------------------------------------------
find_program(CLANGXX_BIN clang++)
find_program(LLVM_DLLTOOL_BIN llvm-dlltool)

if(CLANGXX_BIN AND LLVM_DLLTOOL_BIN)
    set(PE_DEF_DIR "${CMAKE_BINARY_DIR}/pe_defs")
    file(MAKE_DIRECTORY "${PE_DEF_DIR}")

    file(WRITE "${PE_DEF_DIR}/kernelx.def"
        "LIBRARY kernelx.dll\n"
        "EXPORTS\n"
        "    OutputDebugStringA\n"
        "    GetConsoleType\n"
        "    XMemAllocDefault\n"
        "    CreateFileW\n"
        "    WriteFile\n"
        "    CloseHandle\n"
        "    XSystemGetTelemetryId\n"
    )

    file(WRITE "${PE_DEF_DIR}/xgameruntime.def"
        "LIBRARY xgameruntime.dll\n"
        "EXPORTS\n"
        "    XTaskQueueCreate\n"
        "    XTaskQueueDispatch\n"
        "    XTaskQueueCloseHandle\n"
        "    XUserGetId\n"
        "    XUserGetTokenAndSignatureUtf16Async\n"
        "    XGameSaveInitializeProvider\n"
        "    XGameSaveCloseProvider\n"
    )

    file(WRITE "${PE_DEF_DIR}/d3d12_x.def"
        "LIBRARY d3d12_x.dll\n"
        "EXPORTS\n"
        "    D3D12XboxCreateDevice\n"
    )

    file(WRITE "${PE_DEF_DIR}/dxgi.def"
        "LIBRARY dxgi.dll\n"
        "EXPORTS\n"
        "    CreateDXGIFactory1\n"
    )

    add_custom_command(
        OUTPUT "${CMAKE_BINARY_DIR}/guest_pe_smoke.exe"
        COMMAND "${LLVM_DLLTOOL_BIN}" -m i386:x86-64 -d "${PE_DEF_DIR}/kernelx.def" -l "${PE_DEF_DIR}/kernelx.lib"
        COMMAND "${LLVM_DLLTOOL_BIN}" -m i386:x86-64 -d "${PE_DEF_DIR}/xgameruntime.def" -l "${PE_DEF_DIR}/xgameruntime.lib"
        COMMAND "${LLVM_DLLTOOL_BIN}" -m i386:x86-64 -d "${PE_DEF_DIR}/d3d12_x.def" -l "${PE_DEF_DIR}/d3d12_x.lib"
        COMMAND "${LLVM_DLLTOOL_BIN}" -m i386:x86-64 -d "${PE_DEF_DIR}/dxgi.def" -l "${PE_DEF_DIR}/dxgi.lib"
        COMMAND "${CLANGXX_BIN}"
            --target=x86_64-pc-windows-msvc
            -fuse-ld=lld
            -std=c++23 -O2 -fno-exceptions -fno-rtti -nostdlib -mno-stack-arg-probe
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/guest_pe_smoke.cpp"
            "${PE_DEF_DIR}/kernelx.lib"
            "${PE_DEF_DIR}/xgameruntime.lib"
            "${PE_DEF_DIR}/d3d12_x.lib"
            "${PE_DEF_DIR}/dxgi.lib"
            -Wl,/entry:GuestMain,/subsystem:console,/base:0x140000000,/dynamicbase
            -o "${CMAKE_BINARY_DIR}/guest_pe_smoke.exe"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tests/guest_pe_smoke.cpp"
        COMMENT "Cross-compiling Xbox Series X|S PE64 Guest Smoke Binary (guest_pe_smoke.exe)"
    )

    add_custom_target(guest_pe_smoke ALL DEPENDS "${CMAKE_BINARY_DIR}/guest_pe_smoke.exe")
    add_dependencies(test_scarlett_boot_cli guest_pe_smoke)
endif()

enable_testing()
add_test(NAME master_boot COMMAND test_master_boot)
add_test(NAME scarlett_boot_cli COMMAND test_scarlett_boot_cli)
set_source_files_properties(src/shader_lifter/dxil_spirv_compiler.cpp PROPERTIES
    COMPILE_DEFINITIONS "SCARLETT_SKIP_WIN32_COMPAT"
    
)

