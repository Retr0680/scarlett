#include "scarlett/loader/pe_mapper.hpp"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>

namespace scarlett::loader {

void ExecuteImageTlsCallbacks(void* image_base, const IMAGE_DATA_DIRECTORY& tls_dir_entry) noexcept {
    if (tls_dir_entry.Size == 0 || !image_base) {
        return;
    }

    const auto base_addr = reinterpret_cast<uintptr_t>(image_base);
    auto* tls_desc = reinterpret_cast<const IMAGE_TLS_DIRECTORY64*>(base_addr + tls_dir_entry.VirtualAddress);

    if (tls_desc->AddressOfCallBacks) {
        auto* callbacks = reinterpret_cast<PIMAGE_TLS_CALLBACK*>(tls_desc->AddressOfCallBacks);
        
        std::fprintf(stdout, "[TLS_ORCHESTRATOR] Initializing TLS Callbacks for image at %p\n", image_base);
        
        for (; *callbacks != nullptr; ++callbacks) {
            std::fprintf(stdout, "  [+] Executing TLS Callback at %p\n", reinterpret_cast<void*>(*callbacks));
            (*callbacks)(image_base, DLL_PROCESS_ATTACH, nullptr);
        }
    }
}

}