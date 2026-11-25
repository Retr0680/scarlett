cmake_minimum_required(VERSION 3.25)
project(ScarlettHLE VERSION 0.1.0 LANGUAGES CXX ASM_MASM)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

add_compile_options(/W4 /WX /permissive- /Zc:__cplusplus /arch:AVX2 /EHsc)
add_link_options(/DYNAMICBASE /HIGHENTROPYVA)

add_executable(scarlett_boot
    src/boot/main.cpp
    src/vmem/unified_memory_win32.cpp
    src/loader/pe_mapper.cpp
    src/diag/thunk_tracer.cpp
    src/kernelx/kernelx_mvp.cpp
)

target_include_directories(scarlett_boot PRIVATE include)
target_link_libraries(scarlett_boot PRIVATE mincore.lib d3d12.lib dxgi.lib dbghelp.lib)