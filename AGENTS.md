# Scarlett Architecture & Constraints

## Build & Verification
- Standard: C++23 (`-std=gnu++23 -Wall -Wextra -Werror`) via CMake + Ninja (`cmake --build build`).
- Targets: Cross-platform Linux (CachyOS/Clang) and Windows (Clang-cl/MSVC).

## Strict Boundaries
- Never include `<windows.h>` or `<sys/mman.h>` inside `scarlett_core`, `scarlett_hle`, or `scarlett_gpu_vk`.
- Isolate all OS calls strictly inside `src/pal/linux/` and `src/pal/win32/`.
- Virtual Arena: 64 GB sparse reserve (`PROT_NONE` / `MEM_RESERVE`), on-demand 64 KB & 4 MB page commits, and physical-to-virtual aliasing (`memfd_create` + `MAP_FIXED` on Linux; `CreateFileMapping` + `MapViewOfFileEx` on Windows).
- 6 GB VRAM Floor (RTX 3050 / 3060 Mobile): Vulkan 1.3 + VMA with `VK_EXT_memory_budget`. Hard 5.0 GB `DEVICE_LOCAL` cap, LRU eviction to `HOST_VISIBLE | HOST_CACHED` RAM, native `BC1`-`BC7` block compression, and mip-level clamping.
