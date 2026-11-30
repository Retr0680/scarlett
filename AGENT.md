# Project Scarlett — Agent Rules

- **Environment:** CachyOS Linux (`fish` shell), Clang/GCC (`-std=gnu++23 -Wall -Wextra -Werror`), CMake + Ninja (`cmake --build build`), Vulkan 1.3, SDL3, `libdxcompiler.so`.
- **Verification:** Always verify edits with `cmake --build build && ./build/test_master_boot` before finishing a task.
- **Architecture:** Preserve all passing stages in `tests/test_master_boot.cpp`, the 64 GB virtual arena (`0x020000000000`), `ms_abi` HLE thunks, 40-bit `SPI_SHADER_PGM_HI_{PS,VS,CS}` masks (`0x000000FFFFFFFFFFULL`), and RDNA2 -> SM 6.6 -> Vulkan 1.3 SPIR-V lifting.
- **Shell:** Use valid Fish shell syntax for terminal commands.
