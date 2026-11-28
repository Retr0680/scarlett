#include "scarlett/cpu/guest_thread_bridge.hpp"
#include "scarlett/gx12/gx12_device.hpp"
#include "scarlett/gx12/gx12_display.hpp"
#include "scarlett/loader/pe_xvc_loader.hpp"
#include "scarlett/vmem/unified_memory.hpp"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <span>
#include <sys/mman.h>
#include <vector>

int main() {
    std::fprintf(stdout, "=== STARTING MASTER RUNTIME PIPELINE INTEGRATION TEST ===\n");

    scarlett::vmem::UnifiedMemoryManager vmem;
    assert(vmem.Initialize().has_value());
    const uint64_t arena_base = reinterpret_cast<uint64_t>(vmem.GetArenaBase());
    assert(arena_base == 0x020000000000ULL);
    std::fprintf(stdout, "[TEST] 64 GB Virtual Arena reserved at base 0x%012llX\n", static_cast<unsigned long long>(arena_base));

    scarlett::gx12::ScarlettDisplayEngine display_engine;
    assert(SUCCEEDED(display_engine.Initialize(nullptr, nullptr, nullptr, 1280, 720)));
    scarlett::gx12::Gx12Context gx12_ctx;
    gx12_ctx.AttachDisplayEngine(&display_engine);

    assert(mprotect(reinterpret_cast<void*>(0x020000010000ULL), 0x60000ULL, PROT_READ | PROT_WRITE) == 0);

    const uint32_t tex_pixels[4] = {0xFF8040FFU, 0xFFC0FF40U, 0xFF4080FFU, 0xFFFFFFFFU};
    std::memcpy(reinterpret_cast<void*>(0x020000020000ULL), tex_pixels, sizeof(tex_pixels));
    scarlett::gx12::Rdna2TextureDescriptor t_desc{};
    t_desc.base_address_256b = static_cast<uint32_t>(0x020000020000ULL >> 8);
    t_desc.word2 = (1U) | (1U << 14);
    const uint32_t tex_slot = gx12_ctx.RegisterRdna2Texture(t_desc, tex_pixels, sizeof(tex_pixels));
    assert(tex_slot > 0U);

    const float quad_verts[24] = {
        -0.5f, -0.5f, 0.0f, 1.0f,  0.5f, -0.5f, 0.0f, 1.0f,  0.5f,  0.5f, 0.0f, 1.0f,
        -0.5f, -0.5f, 0.0f, 1.0f,  0.5f,  0.5f, 0.0f, 1.0f, -0.5f,  0.5f, 0.0f, 1.0f
    };
    std::memcpy(reinterpret_cast<void*>(0x020000030000ULL), quad_verts, sizeof(quad_verts));
    const uint32_t vbuf_slot = gx12_ctx.RegisterRdna2Buffer(0x020000030000ULL, quad_verts, sizeof(quad_verts));
    assert(vbuf_slot > 0U);

    const uint16_t quad_indices[6] = {0, 1, 2, 3, 4, 5};
    std::memcpy(reinterpret_cast<void*>(0x020000053000ULL), quad_indices, sizeof(quad_indices));

    const uint32_t mubuf_vs_isa[] = {0xE01C2000U, 0x80030100U, 0xBF8C000CU, 0x00000000U};
    const uint32_t guest_ps_isa[] = {0xF0881F00U, 0x00820004U, 0xBF8C000CU, 0x00000000U};
    const uint32_t pm4_cs_isa[]   = {0xF0881F00U, 0x00820004U, 0xF08C1F00U, 0x00820000U, 0xBF8C000CU, 0x00000000U};
    gx12_ctx.SetGraphicsShaderMicrocode(mubuf_vs_isa, guest_ps_isa);

    const uint64_t pm4_vs_va = 0x020000050000ULL;
    const uint64_t pm4_ps_va = 0x020000051000ULL;
    const uint64_t pm4_cs_va = 0x020000052000ULL;
    const uint64_t pm4_ib_va = 0x020000053000ULL;
    std::memcpy(reinterpret_cast<void*>(pm4_vs_va), mubuf_vs_isa, sizeof(mubuf_vs_isa));
    std::memcpy(reinterpret_cast<void*>(pm4_ps_va), guest_ps_isa, sizeof(guest_ps_isa));
    std::memcpy(reinterpret_cast<void*>(pm4_cs_va), pm4_cs_isa, sizeof(pm4_cs_isa));

    auto make_pm4_type3 = [](uint32_t opcode, uint32_t body_dwords) -> uint32_t { return (3U << 30) | ((body_dwords - 1U) << 16) | ((opcode & 0xFFU) << 8); };
    const std::vector<uint32_t> pm4_ring = {
        make_pm4_type3(0x76U, 3U), 0x0048U, static_cast<uint32_t>(pm4_vs_va >> 8), static_cast<uint32_t>(pm4_vs_va >> 40),
        make_pm4_type3(0x76U, 3U), 0x0008U, static_cast<uint32_t>(pm4_ps_va >> 8), static_cast<uint32_t>(pm4_ps_va >> 40),
        make_pm4_type3(0x76U, 2U), 0x004FU, vbuf_slot,
        make_pm4_type3(0x76U, 4U), 0x001DU, tex_slot, 0U, (1U << 16),
        make_pm4_type3(0x27U, 5U), 6U, static_cast<uint32_t>(pm4_ib_va & 0xFFFFFFFFULL), static_cast<uint32_t>(pm4_ib_va >> 32), 6U, 0U,
        make_pm4_type3(0x2DU, 2U), 6U, 0U,
        make_pm4_type3(0x76U, 3U), 0x0200U, static_cast<uint32_t>(pm4_cs_va >> 8), static_cast<uint32_t>(pm4_cs_va >> 40),
        make_pm4_type3(0x76U, 4U), 0x0251U, tex_slot, 0U, (1U << 16),
        make_pm4_type3(0x15U, 4U), 1U, 1U, 1U, 0U
    };
    uint32_t pm4_packets_executed = 0;
    assert(gx12_ctx.ExecutePm4CommandBuffer(pm4_ring, &pm4_packets_executed));
    assert(pm4_packets_executed == 9U);
    std::fprintf(stdout, "[TEST] RDNA2 PM4 Ring Buffer (%u packets) Verified on RTX 3060.\n\n", pm4_packets_executed);

    {
        std::vector<uint8_t> pkg(0x3000, 0);
        std::memcpy(pkg.data() + 0x200, "msft-xvd", 8);
        uint8_t* pe = pkg.data() + 0x1000;
        *reinterpret_cast<uint16_t*>(pe + 0x00) = 0x5A4DU;
        *reinterpret_cast<uint32_t*>(pe + 0x3C) = 0x80U;
        uint8_t* nt = pe + 0x80;
        nt[0] = 'P'; nt[1] = 'E';
        *reinterpret_cast<uint16_t*>(nt + 4)  = 0x8664U;
        *reinterpret_cast<uint16_t*>(nt + 6)  = 3U;
        *reinterpret_cast<uint16_t*>(nt + 20) = 240U;
        uint8_t* opt = nt + 24;
        *reinterpret_cast<uint16_t*>(opt + 0)   = 0x020BU;
        *reinterpret_cast<uint32_t*>(opt + 16)  = 0x1000U;
        *reinterpret_cast<uint64_t*>(opt + 24)  = 0x140000000ULL;
        *reinterpret_cast<uint32_t*>(opt + 56)  = 0x5000U;
        *reinterpret_cast<uint32_t*>(opt + 60)  = 0x400U;
        *reinterpret_cast<uint32_t*>(opt + 108) = 16U;
        *reinterpret_cast<uint32_t*>(opt + 112 + 1 * 8) = 0x2000U;
        *reinterpret_cast<uint32_t*>(opt + 116 + 1 * 8) = 40U;
        *reinterpret_cast<uint32_t*>(opt + 112 + 5 * 8) = 0x3080U;
        *reinterpret_cast<uint32_t*>(opt + 116 + 5 * 8) = 12U;

        auto write_sec = [&](uint8_t* s, const char* nm, uint32_t vsz, uint32_t va, uint32_t rsz, uint32_t raw, uint32_t ch) {
            std::memcpy(s, nm, std::strlen(nm));
            *reinterpret_cast<uint32_t*>(s + 8)  = vsz;
            *reinterpret_cast<uint32_t*>(s + 12) = va;
            *reinterpret_cast<uint32_t*>(s + 16) = rsz;
            *reinterpret_cast<uint32_t*>(s + 20) = raw;
            *reinterpret_cast<uint32_t*>(s + 36) = ch;
        };
        uint8_t* secs = opt + 240;
        write_sec(secs + 0,  ".text",  0x1000U, 0x1000U, 0x400U, 0x400U, 0x60000020U);
        write_sec(secs + 40, ".rdata", 0x1000U, 0x2000U, 0x400U, 0x800U, 0x40000040U);
        write_sec(secs + 80, ".data",  0x2000U, 0x3000U, 0x400U, 0xC00U, 0xC0000040U);

        const uint8_t guest_x64_code[] = {0x48,0x83,0xEC,0x38,0x65,0x48,0x8B,0x04,0x25,0x30,0x00,0x00,0x00,0x31,0xC9,0x31,0xD2,0x45,0x31,0xC0,0x4C,0x8D,0x4C,0x24,0x20,0xFF,0x15,0x31,0x10,0x00,0x00,0x48,0x8B,0x44,0x24,0x20,0x48,0x83,0xC4,0x38,0xC3};
        std::memcpy(pe + 0x400, guest_x64_code, sizeof(guest_x64_code));

        *reinterpret_cast<uint32_t*>(pe + 0x800 + 0)  = 0x2040U;
        *reinterpret_cast<uint32_t*>(pe + 0x800 + 12) = 0x2060U;
        *reinterpret_cast<uint32_t*>(pe + 0x800 + 16) = 0x2050U;
        *reinterpret_cast<uint64_t*>(pe + 0x840) = 0x2070ULL;
        *reinterpret_cast<uint64_t*>(pe + 0x850) = 0x2070ULL;
        std::memcpy(pe + 0x860, "d3d12_x.dll", 12);
        std::memcpy(pe + 0x872, "D3D12XboxCreateDevice", 22);
        *reinterpret_cast<uint64_t*>(pe + 0xC00) = 0x140001000ULL;
        *reinterpret_cast<uint32_t*>(pe + 0xC80) = 0x3000U;
        *reinterpret_cast<uint32_t*>(pe + 0xC84) = 12U;
        *reinterpret_cast<uint16_t*>(pe + 0xC88) = (10U << 12) | 0x000U;

        scarlett::cpu::GuestThreadContext guest_thread(0x020002000000ULL, &gx12_ctx);
        assert(guest_thread.InitializeThreadEnvironment());
        scarlett::loader::PeXvcLoader loader;
        guest_thread.BindDefaultHleThunks(loader);

        scarlett::loader::LoadedImage img{};
        const uint64_t image_guest_base = 0x020001000000ULL;
        assert(loader.LoadFromMemory(pkg, image_guest_base, img));
        assert(img.from_xvc_package);
        assert(img.sections.size() == 3);
        assert(img.relocs_applied == 1);
        assert(img.imports_resolved == 1);
        assert(*reinterpret_cast<const uint64_t*>(image_guest_base + 0x3000U) == image_guest_base + 0x1000U);

        const uint64_t guest_ret = guest_thread.ExecuteEntryPoint(img.entry_point_va, img.mapped_base);
        assert(guest_thread.stats().d3d12x_calls == 1U);
        assert(guest_ret == guest_thread.stats().last_device_handle && guest_ret >= 0x020002800000ULL);

        auto* dev_com = reinterpret_cast<void*>(guest_ret);
        auto** dev_vtbl = *reinterpret_cast<uint64_t***>(dev_com);
        using FnCreateQueue      = int32_t (__attribute__((ms_abi)) *)(void*, const void*, const void*, void**);
        using FnCreatePso        = int32_t (__attribute__((ms_abi)) *)(void*, const void*, const void*, void**);
        using FnCreateComputePso = int32_t (__attribute__((ms_abi)) *)(void*, const void*, const void*, void**);
        using FnCreateCmd        = int32_t (__attribute__((ms_abi)) *)(void*, uint32_t, uint32_t, void*, void*, const void*, void**);
        using FnCreateHeap       = int32_t (__attribute__((ms_abi)) *)(void*, const void*, const void*, void**);
        using FnGetIncSize       = uint32_t (__attribute__((ms_abi)) *)(void*, uint32_t);
        using FnCreateRootSig    = int32_t (__attribute__((ms_abi)) *)(void*, uint32_t, const void*, size_t, const void*, void**);
        using FnCreateFence      = int32_t (__attribute__((ms_abi)) *)(void*, uint64_t, uint32_t, const void*, void**);
        using FnCreateSrv        = void (__attribute__((ms_abi)) *)(void*, void*, const void*, uint64_t);
        using FnCreateRes        = int32_t (__attribute__((ms_abi)) *)(void*, const void*, uint32_t, const void*, uint32_t, const void*, const void*, void**);

        using FnCreateAlloc = int32_t (__attribute__((ms_abi)) *)(void*, uint32_t, const void*, void**);
        using FnResetAlloc  = int32_t (__attribute__((ms_abi)) *)(void*);
        void* cmd_alloc = nullptr;
        assert(reinterpret_cast<FnCreateAlloc>(static_cast<uintptr_t>(reinterpret_cast<const uint64_t*>(dev_vtbl)[9]))(dev_com, 0U, nullptr, &cmd_alloc) == 0 && cmd_alloc != nullptr);
        void* cmd_queue = nullptr;
        assert(reinterpret_cast<FnCreateQueue>(dev_vtbl[8])(dev_com, nullptr, nullptr, &cmd_queue) == 0 && cmd_queue != nullptr);

        struct { void* root_sig; const void* vs_ptr; size_t vs_len; const void* ps_ptr; size_t ps_len; } pso_desc{nullptr, mubuf_vs_isa, sizeof(mubuf_vs_isa), guest_ps_isa, sizeof(guest_ps_isa)};
        void* pso_obj = nullptr;
        assert(reinterpret_cast<FnCreatePso>(dev_vtbl[10])(dev_com, &pso_desc, nullptr, &pso_obj) == 0 && pso_obj != nullptr);

        struct { void* root_sig; const void* cs_ptr; size_t cs_len; uint32_t mask; const void* cache_p; size_t cache_l; uint32_t flags; } cs_pso_desc{nullptr, pm4_cs_isa, sizeof(pm4_cs_isa), 0U, nullptr, 0U, 0U};
        void* cs_pso_obj = nullptr;
        assert(reinterpret_cast<FnCreateComputePso>(dev_vtbl[11])(dev_com, &cs_pso_desc, nullptr, &cs_pso_obj) == 0 && cs_pso_obj != nullptr);

        const uint32_t fake_rootsig_blob[4] = {0x43425844U, 1U, 0U, 16U};
        void* root_sig_obj = nullptr;
        assert(reinterpret_cast<FnCreateRootSig>(dev_vtbl[16])(dev_com, 0U, fake_rootsig_blob, sizeof(fake_rootsig_blob), nullptr, &root_sig_obj) == 0 && root_sig_obj != nullptr);

        void* fence_obj = nullptr;
        assert(reinterpret_cast<FnCreateFence>(dev_vtbl[36])(dev_com, 0ULL, 0U, nullptr, &fence_obj) == 0 && fence_obj != nullptr);

        struct { uint32_t dim; uint64_t align; uint64_t w; uint32_t h; uint16_t d; uint16_t mips; uint32_t fmt; } buf_desc{1U, 0ULL, 256ULL, 1U, 1U, 1U, 0U};
        void* src_buf = nullptr;
        void* dst_buf = nullptr;
        assert(reinterpret_cast<FnCreateRes>(dev_vtbl[27])(dev_com, nullptr, 0U, &buf_desc, 0U, nullptr, nullptr, &src_buf) == 0 && src_buf != nullptr);
        assert(reinterpret_cast<FnCreateRes>(dev_vtbl[27])(dev_com, nullptr, 0U, &buf_desc, 0U, nullptr, nullptr, &dst_buf) == 0 && dst_buf != nullptr);

        auto** src_vtbl = *reinterpret_cast<uint64_t***>(src_buf);
        auto** dst_vtbl = *reinterpret_cast<uint64_t***>(dst_buf);
        using FnResMap   = int32_t (__attribute__((ms_abi)) *)(void*, uint32_t, const void*, void**);
        using FnGetGpuVa = uint64_t (__attribute__((ms_abi)) *)(void*);
        void* mapped_src = nullptr;
        void* mapped_dst = nullptr;
        assert(reinterpret_cast<FnResMap>(src_vtbl[8])(src_buf, 0U, nullptr, &mapped_src) == 0 && mapped_src != nullptr);
        assert(reinterpret_cast<FnResMap>(dst_vtbl[8])(dst_buf, 0U, nullptr, &mapped_dst) == 0 && mapped_dst != nullptr);
        const uint32_t stage_pattern[4] = {0x11223344U, 0x55667788U, 0x99AABBCCU, 0xDDEEFF00U};
        std::memcpy(mapped_src, stage_pattern, sizeof(stage_pattern));
        std::memset(mapped_dst, 0, 256);

        struct { uint32_t dim; uint64_t align; uint64_t w; uint32_t h; uint16_t d; uint16_t mips; uint32_t fmt; } tex_res_desc{3U, 0ULL, 2ULL, 2U, 1U, 1U, 28U};
        void* tex_res_obj = nullptr;
        assert(reinterpret_cast<FnCreateRes>(dev_vtbl[27])(dev_com, nullptr, 0U, &tex_res_desc, 0U, nullptr, nullptr, &tex_res_obj) == 0 && tex_res_obj != nullptr);
        auto** res_vtbl = *reinterpret_cast<uint64_t***>(tex_res_obj);
        void* mapped_tex = nullptr;
        assert(reinterpret_cast<FnResMap>(res_vtbl[8])(tex_res_obj, 0U, nullptr, &mapped_tex) == 0 && mapped_tex != nullptr);
        std::memcpy(mapped_tex, tex_pixels, sizeof(tex_pixels));

        struct { uint32_t type; uint32_t num_descriptors; uint32_t flags; uint32_t node_mask; } heap_desc{0U, 16U, 1U, 0U};
        void* srv_heap = nullptr;
        assert(reinterpret_cast<FnCreateHeap>(dev_vtbl[14])(dev_com, &heap_desc, nullptr, &srv_heap) == 0 && srv_heap != nullptr);
        const uint32_t inc_size = reinterpret_cast<FnGetIncSize>(dev_vtbl[15])(dev_com, 0U);
        assert(inc_size == 32U);

        auto** heap_vtbl = *reinterpret_cast<uint64_t***>(srv_heap);
        using FnGetCpuStart = uint64_t* (__attribute__((ms_abi)) *)(void*, uint64_t*);
        uint64_t cpu_start = 0;
        assert(reinterpret_cast<FnGetCpuStart>(heap_vtbl[9])(srv_heap, &cpu_start) == &cpu_start && cpu_start >= 0x020002800000ULL);

        struct { uint32_t fmt; uint32_t dim; uint32_t mapping; uint64_t a; uint64_t b; } srv_desc{28U, 4U, 0x1688U, 0ULL, 1ULL};
        const uint64_t slot3_desc = cpu_start + 3ULL * inc_size;
        reinterpret_cast<FnCreateSrv>(dev_vtbl[18])(dev_com, tex_res_obj, &srv_desc, slot3_desc);
        assert(guest_thread.stats().last_bound_srv_slot > 0U);

        void* cmd_list = nullptr;
        assert(reinterpret_cast<FnCreateCmd>(dev_vtbl[12])(dev_com, 0U, 0U, nullptr, pso_obj, nullptr, &cmd_list) == 0 && cmd_list != nullptr);
        auto** cl_vtbl = *reinterpret_cast<uint64_t***>(cmd_list);
        using FnSetDescHeaps    = void (__attribute__((ms_abi)) *)(void*, uint32_t, void* const*);
        using FnSetPso          = void (__attribute__((ms_abi)) *)(void*, void*);
        using FnSetRootSig      = void (__attribute__((ms_abi)) *)(void*, void*);
        using FnSetRootTable    = void (__attribute__((ms_abi)) *)(void*, uint32_t, uint64_t);
        using FnSetRootConsts   = void (__attribute__((ms_abi)) *)(void*, uint32_t, uint32_t, const void*, uint32_t);
        using FnDrawInst        = void (__attribute__((ms_abi)) *)(void*, uint32_t, uint32_t, uint32_t, uint32_t);
        using FnDispatch        = void (__attribute__((ms_abi)) *)(void*, uint32_t, uint32_t, uint32_t);
        using FnCopyResource    = void (__attribute__((ms_abi)) *)(void*, void*, void*);
        using FnCopyBufRegion = void (__attribute__((ms_abi)) *)(void*, void*, uint64_t, void*, uint64_t, uint64_t);
        using FnResBarrier    = void (__attribute__((ms_abi)) *)(void*, uint32_t, const void*);

        struct { uint32_t type; uint32_t flags; void* p_res; uint32_t subres; uint32_t before; uint32_t after; } barrier_desc{0U, 0U, dst_buf, 0U, 4U, 1U};

        reinterpret_cast<FnCopyBufRegion>(cl_vtbl[48])(cmd_list, dst_buf, 16ULL, src_buf, 0ULL, 16ULL);
        assert(reinterpret_cast<FnGetGpuVa>(src_vtbl[11])(src_buf) >= 0x020003000000ULL);
        assert(reinterpret_cast<FnGetGpuVa>(dst_vtbl[11])(dst_buf) >= 0x020003000000ULL);
        reinterpret_cast<FnCopyResource>(cl_vtbl[47])(cmd_list, dst_buf, src_buf);
        reinterpret_cast<FnResBarrier>(cl_vtbl[26])(cmd_list, 1U, &barrier_desc);

        void* heaps[1] = {srv_heap};
        reinterpret_cast<FnSetDescHeaps>(cl_vtbl[28])(cmd_list, 1U, heaps);
        reinterpret_cast<FnSetRootSig>(cl_vtbl[30])(cmd_list, root_sig_obj);
        reinterpret_cast<FnSetRootTable>(cl_vtbl[32])(cmd_list, 0U, slot3_desc);
        reinterpret_cast<FnDrawInst>(cl_vtbl[12])(cmd_list, 6U, 1U, 0U, 0U);

        const uint32_t cs_push_consts[2] = {0x12345678U, 0xCAFEBABEU};
        reinterpret_cast<FnSetPso>(cl_vtbl[25])(cmd_list, cs_pso_obj);
        reinterpret_cast<FnSetRootSig>(cl_vtbl[29])(cmd_list, root_sig_obj);
        reinterpret_cast<FnSetRootTable>(cl_vtbl[31])(cmd_list, 0U, slot3_desc);
        reinterpret_cast<FnSetRootConsts>(cl_vtbl[35])(cmd_list, 1U, 2U, cs_push_consts, 0U);
        reinterpret_cast<FnDispatch>(cl_vtbl[14])(cmd_list, 1U, 1U, 1U);

        auto** q_vtbl = *reinterpret_cast<uint64_t***>(cmd_queue);
        using FnExecLists = void (__attribute__((ms_abi)) *)(void*, uint32_t, void* const*);
        using FnSignal    = int32_t (__attribute__((ms_abi)) *)(void*, void*, uint64_t);
        using FnQueueWait = int32_t (__attribute__((ms_abi)) *)(void*, void*, uint64_t);
        using FnCloseCmdList = int32_t (__attribute__((ms_abi)) *)(void*);
        using FnResetCmdList = int32_t (__attribute__((ms_abi)) *)(void*, void*, void*);
        assert(reinterpret_cast<FnCloseCmdList>(static_cast<uintptr_t>(reinterpret_cast<const uint64_t*>(cl_vtbl)[9]))(cmd_list) == 0);
        void* lists[1] = {cmd_list};
        reinterpret_cast<FnExecLists>(q_vtbl[10])(cmd_queue, 1U, lists);
        assert(std::memcmp(mapped_dst, mapped_src, 16) == 0);
        assert(reinterpret_cast<FnResetAlloc>(static_cast<uintptr_t>(reinterpret_cast<const uint64_t*>(*reinterpret_cast<const uint64_t* const*>(cmd_alloc))[8]))(cmd_alloc) == 0);
        assert(reinterpret_cast<FnResetCmdList>(static_cast<uintptr_t>(reinterpret_cast<const uint64_t*>(cl_vtbl)[4]))(cmd_list, cmd_alloc, pso_obj) == 0);
        assert(guest_thread.stats().com_reset_allocator_calls == 1U);
        assert(reinterpret_cast<FnCloseCmdList>(static_cast<uintptr_t>(reinterpret_cast<const uint64_t*>(cl_vtbl)[9]))(cmd_list) == 0);
        assert(guest_thread.stats().com_close_cmdlist_calls == 2U);
        assert(guest_thread.stats().com_reset_cmdlist_calls == 1U);
        assert(reinterpret_cast<FnSignal>(q_vtbl[14])(cmd_queue, fence_obj, 42ULL) == 0);

        const auto* f_vtbl = *reinterpret_cast<const uint64_t* const*>(fence_obj);
        using FnGetCompletedVal = uint64_t (__attribute__((ms_abi)) *)(void*);
        using FnFenceSignal     = int32_t (__attribute__((ms_abi)) *)(void*, uint64_t);
        using FnSetEventOnComp  = int32_t (__attribute__((ms_abi)) *)(void*, uint64_t, void*);
        assert(reinterpret_cast<FnGetCompletedVal>(f_vtbl[7])(fence_obj) == 42ULL);
        assert(reinterpret_cast<FnFenceSignal>(f_vtbl[8])(fence_obj, 77ULL) == 0);
        assert(reinterpret_cast<FnQueueWait>(q_vtbl[15])(cmd_queue, fence_obj, 77ULL) == 0);
        assert(reinterpret_cast<FnSetEventOnComp>(f_vtbl[9])(fence_obj, 77ULL, nullptr) == 0);
        assert(gx12_ctx.PresentFrame(1U));
        assert(reinterpret_cast<FnGetCompletedVal>(f_vtbl[7])(fence_obj) == 77ULL);
        assert(reinterpret_cast<FnResetAlloc>(static_cast<uintptr_t>(reinterpret_cast<const uint64_t*>(*reinterpret_cast<const uint64_t* const*>(cmd_alloc))[8]))(cmd_alloc) == 0);
        assert(reinterpret_cast<FnResetCmdList>(static_cast<uintptr_t>(reinterpret_cast<const uint64_t*>(cl_vtbl)[4]))(cmd_list, cmd_alloc, pso_obj) == 0);
        reinterpret_cast<FnCopyBufRegion>(cl_vtbl[48])(cmd_list, dst_buf, 32ULL, src_buf, 0ULL, 16ULL);
        assert(reinterpret_cast<FnCloseCmdList>(static_cast<uintptr_t>(reinterpret_cast<const uint64_t*>(cl_vtbl)[9]))(cmd_list) == 0);
        reinterpret_cast<FnExecLists>(q_vtbl[10])(cmd_queue, 1U, lists);
        assert(reinterpret_cast<FnSignal>(q_vtbl[14])(cmd_queue, fence_obj, 120ULL) == 0);
        assert(reinterpret_cast<FnGetCompletedVal>(f_vtbl[7])(fence_obj) == 120ULL);
        assert(reinterpret_cast<FnFenceSignal>(f_vtbl[8])(fence_obj, 155ULL) == 0);
        assert(reinterpret_cast<FnQueueWait>(q_vtbl[15])(cmd_queue, fence_obj, 155ULL) == 0);
        assert(reinterpret_cast<FnGetCompletedVal>(f_vtbl[7])(fence_obj) == 155ULL);
        assert(guest_thread.stats().com_reset_allocator_calls == 2U);
        assert(guest_thread.stats().com_reset_cmdlist_calls == 2U);
        assert(guest_thread.stats().com_close_cmdlist_calls == 3U);
        assert(gx12_ctx.PresentFrame(1U));
        assert(gx12_ctx.GetPresentCount() == 2ULL);
        void* swap_chain = scarlett::cpu::CreateGuestSwapChain(&gx12_ctx, 3U);
        assert(swap_chain != nullptr);
        const auto* sc_vtbl = *reinterpret_cast<const uint64_t* const*>(swap_chain);
        using FnSwapPresent = int32_t (__attribute__((ms_abi)) *)(void*, uint32_t, uint32_t);
        assert(reinterpret_cast<FnSwapPresent>(static_cast<uintptr_t>(sc_vtbl[8]))(swap_chain, 1U, 0U) == 0);
        assert(gx12_ctx.GetPresentCount() == 3ULL);
        assert(guest_thread.stats().com_swapchain_present_calls == 1U);
        void* dxgi_factory = scarlett::cpu::CreateGuestDxgiFactory(&gx12_ctx);
        assert(dxgi_factory != nullptr);
        const auto* dxgi_vtbl = *reinterpret_cast<const uint64_t* const*>(dxgi_factory);
        using FnCreateSwapChain = int32_t (__attribute__((ms_abi)) *)(void*, void*, const void*, void**);
        void* factory_sc = nullptr;
        assert(reinterpret_cast<FnCreateSwapChain>(static_cast<uintptr_t>(dxgi_vtbl[10]))(dxgi_factory, nullptr, nullptr, &factory_sc) == 0);
        assert(factory_sc != nullptr);
        const auto* f_sc_vtbl = *reinterpret_cast<const uint64_t* const*>(factory_sc);
        using FnSwapPresent = int32_t (__attribute__((ms_abi)) *)(void*, uint32_t, uint32_t);
        assert(reinterpret_cast<FnSwapPresent>(static_cast<uintptr_t>(f_sc_vtbl[8]))(factory_sc, 1U, 0U) == 0);
        assert(guest_thread.stats().com_factory_create_swapchain_calls == 1U);
        using FnCreateFactory1 = int32_t (__attribute__((ms_abi)) *)(const void*, void**);
        using FnCreateFactory2 = int32_t (__attribute__((ms_abi)) *)(uint32_t, const void*, void**);
        void* hle_f1 = nullptr;
        void* hle_f2 = nullptr;
        assert(reinterpret_cast<FnCreateFactory1>(reinterpret_cast<uintptr_t>(&scarlett::cpu::Hle_CreateDXGIFactory1))(nullptr, &hle_f1) == 0);
        assert(hle_f1 != nullptr);
        assert(reinterpret_cast<FnCreateFactory2>(reinterpret_cast<uintptr_t>(&scarlett::cpu::Hle_CreateDXGIFactory2))(0U, nullptr, &hle_f2) == 0);
        assert(hle_f2 != nullptr);
        assert(guest_thread.stats().hle_create_dxgi_factory_calls == 2U);
        using FnD3D12CreateDevice = int32_t (__attribute__((ms_abi)) *)(void*, uint32_t, const void*, void**);
        void* d3d12_dev = nullptr;
        assert(reinterpret_cast<FnD3D12CreateDevice>(reinterpret_cast<uintptr_t>(&scarlett::cpu::Hle_D3D12CreateDevice))(nullptr, 0U, nullptr, &d3d12_dev) == 0);
        assert(d3d12_dev != nullptr);
        assert(guest_thread.stats().hle_create_d3d12_device_calls == 1U);
        std::fprintf(stdout, "[TEST] D3D12CreateDevice ms_abi Thunk (Dev=0x%012llX, Calls=%u) Verified.\n\n",
                     static_cast<unsigned long long>(static_cast<uintptr_t>(reinterpret_cast<uint64_t>(d3d12_dev))),
                     guest_thread.stats().hle_create_d3d12_device_calls);
        // Build minimal synthetic PE32+ image importing d3d12.dll!D3D12CreateDevice and dxgi.dll!CreateDXGIFactory1
        auto build_dx_pe32plus = []() -> std::vector<uint8_t> {
            const uint32_t header_size = 0x200U;
            const uint32_t text_rva    = 0x1000U;
            const uint32_t rdata_rva   = 0x2000U;
            const uint32_t sec_size    = 0x200U;
            std::vector<uint8_t> img(header_size + sec_size * 2U, 0U);
            auto w16 = [&](size_t off, uint16_t v) { std::memcpy(img.data() + off, &v, sizeof(v)); };
            auto w32 = [&](size_t off, uint32_t v) { std::memcpy(img.data() + off, &v, sizeof(v)); };
            auto w64 = [&](size_t off, uint64_t v) { std::memcpy(img.data() + off, &v, sizeof(v)); };
            // DOS header
            w16(0x00, 0x5A4DU); // MZ
            w32(0x3C, 0x80U);   // e_lfanew
            // PE signature + IMAGE_FILE_HEADER (x64, 2 sections, OptionalHeaderSize=0xF0)
            w32(0x80, 0x00004550U);
            w16(0x84, 0x8664U);
            w16(0x86, 2U);
            w16(0x94, 0x00F0U);
            // PE32+ Optional Header at 0x98
            const size_t opt = 0x98U;
            w16(opt + 0x00, 0x020BU); // PE32+ magic
            w32(opt + 0x10, text_rva); // AddressOfEntryPoint
            w64(opt + 0x18, 0x0000000140000000ULL); // ImageBase
            w32(opt + 0x20, 0x1000U); // SectionAlignment
            w32(opt + 0x24, 0x200U);  // FileAlignment
            w32(opt + 0x38, 0x4000U); // SizeOfImage
            w32(opt + 0x3C, header_size); // SizeOfHeaders
            w32(opt + 0x5C, 16U); // NumberOfRvaAndSizes
            // DataDirectory[1] = Import Table at opt + 0x78
            w32(opt + 0x78, rdata_rva);
            w32(opt + 0x7C, 60U); // 3 IMAGE_IMPORT_DESCRIPTORs (20B each)
            // Section 0: .text at 0x188
            const size_t s0 = 0x188U;
            std::memcpy(img.data() + s0, ".text", 5);
            w32(s0 + 0x08, 0x200U); w32(s0 + 0x0C, text_rva);
            w32(s0 + 0x10, sec_size); w32(s0 + 0x14, header_size);
            w32(s0 + 0x24, 0x60000020U);
            // Section 1: .rdata at 0x1B0
            const size_t s1 = 0x1B0U;
            std::memcpy(img.data() + s1, ".rdata", 6);
            w32(s1 + 0x08, 0x200U); w32(s1 + 0x0C, rdata_rva);
            w32(s1 + 0x10, sec_size); w32(s1 + 0x14, header_size + sec_size);
            w32(s1 + 0x24, 0x40000040U);
            // .text stub (ret = 0xC3) at file offset header_size
            img[header_size] = 0xC3U;
            // .rdata layout starting at rdata_off = header_size + sec_size:
            // [0x00..0x3B]: 3 import descriptors (d3d12.dll, dxgi.dll, null terminator)
            // [0x40..0x4F]: ILT/IAT for d3d12.dll (slot0=0x2080, slot1=0)
            // [0x50..0x5F]: ILT/IAT for dxgi.dll  (slot0=0x2090, slot1=0)
            // [0x68..0x72]: "d3d12.dll "
            // [0x74..0x7D]: "dxgi.dll "
            // [0x80..0x92]: Hint(0) + "D3D12CreateDevice "
            // [0x94..0xA7]: Hint(0) + "CreateDXGIFactory1 "
            const size_t rd = header_size + sec_size;
            // Desc 0: d3d12.dll
            w32(rd + 0x00, rdata_rva + 0x40U); // OriginalFirstThunk
            w32(rd + 0x0C, rdata_rva + 0x68U); // Name RVA
            w32(rd + 0x10, rdata_rva + 0x40U); // FirstThunk (IAT)
            // Desc 1: dxgi.dll
            w32(rd + 0x14, rdata_rva + 0x50U); // OriginalFirstThunk
            w32(rd + 0x20, rdata_rva + 0x74U); // Name RVA
            w32(rd + 0x24, rdata_rva + 0x50U); // FirstThunk (IAT)
            // Thunk RVAs
            w64(rd + 0x40, static_cast<uint64_t>(rdata_rva + 0x80U));
            w64(rd + 0x50, static_cast<uint64_t>(rdata_rva + 0x94U));
            // Strings & Hint/Name entries
            std::memcpy(img.data() + rd + 0x68, "d3d12.dll", 10);
            std::memcpy(img.data() + rd + 0x74, "dxgi.dll", 9);
            w16(rd + 0x80, 0U);
            std::memcpy(img.data() + rd + 0x82, "D3D12CreateDevice", 18);
            w16(rd + 0x94, 0U);
            std::memcpy(img.data() + rd + 0x96, "CreateDXGIFactory1", 19);
            return img;
        };
        scarlett::loader::PeXvcLoader import_loader;
        guest_thread.BindDefaultHleThunks(import_loader);
        const auto dx_pe_bytes = build_dx_pe32plus();
        scarlett::loader::LoadedImage dx_pe_img{};
        assert(import_loader.LoadFromMemory(dx_pe_bytes, 0x020001800000ULL, dx_pe_img));
        const uint64_t iat_d3d12_addr = 0x020001800000ULL + 0x2000ULL + 0x40ULL;
        const uint64_t iat_dxgi_addr  = 0x020001800000ULL + 0x2000ULL + 0x50ULL;
        const uint64_t resolved_d3d12 = *reinterpret_cast<const uint64_t*>(static_cast<uintptr_t>(iat_d3d12_addr));
        const uint64_t resolved_dxgi  = *reinterpret_cast<const uint64_t*>(static_cast<uintptr_t>(iat_dxgi_addr));
        assert(resolved_d3d12 != 0ULL);
        assert(resolved_dxgi != 0ULL);
        void* pe_dev = nullptr;
        void* pe_fac = nullptr;
        assert(reinterpret_cast<FnD3D12CreateDevice>(static_cast<uintptr_t>(resolved_d3d12))(nullptr, 0U, nullptr, &pe_dev) == 0);
        assert(pe_dev != nullptr);
        assert(reinterpret_cast<FnCreateFactory1>(static_cast<uintptr_t>(resolved_dxgi))(nullptr, &pe_fac) == 0);
        assert(pe_fac != nullptr);
        std::fprintf(stdout, "[TEST] PeXvcLoader Import Resolution (d3d12!D3D12CreateDevice=0x%012llX, dxgi!CreateDXGIFactory1=0x%012llX) Verified.\n\n",
                     static_cast<unsigned long long>(resolved_d3d12),
                     static_cast<unsigned long long>(resolved_dxgi));
        // Wrap the d3d12.dll + dxgi.dll PE32+ image inside an XVC container (msft-xvd @ 0x200, PE @ 0x1000)
        std::vector<uint8_t> xvc_pkg(0x1000U + dx_pe_bytes.size(), 0U);
        std::memcpy(xvc_pkg.data() + 0x200U, "msft-xvd", 8);
        std::memcpy(xvc_pkg.data() + 0x1000U, dx_pe_bytes.data(), dx_pe_bytes.size());
        scarlett::loader::LoadedImage xvc_dx_img{};
        assert(import_loader.LoadFromMemory(xvc_pkg, 0x020001800000ULL, xvc_dx_img));
        assert(xvc_dx_img.from_xvc_package);
        assert(xvc_dx_img.imports_resolved == 2U);
        const uint64_t xvc_resolved_d3d12 = *reinterpret_cast<const uint64_t*>(static_cast<uintptr_t>(iat_d3d12_addr));
        const uint64_t xvc_resolved_dxgi  = *reinterpret_cast<const uint64_t*>(static_cast<uintptr_t>(iat_dxgi_addr));
        assert(xvc_resolved_d3d12 == resolved_d3d12);
        assert(xvc_resolved_dxgi == resolved_dxgi);
        void* xvc_pe_dev = nullptr;
        void* xvc_pe_fac = nullptr;
        assert(reinterpret_cast<FnD3D12CreateDevice>(static_cast<uintptr_t>(xvc_resolved_d3d12))(nullptr, 0U, nullptr, &xvc_pe_dev) == 0);
        assert(xvc_pe_dev != nullptr);
        assert(reinterpret_cast<FnCreateFactory1>(static_cast<uintptr_t>(xvc_resolved_dxgi))(nullptr, &xvc_pe_fac) == 0);
        assert(xvc_pe_fac != nullptr);
        std::fprintf(stdout, "[TEST] XVC-Wrapped PE32+ Import Resolution (FromXvc=%d, Dev=0x%012llX, Fac=0x%012llX) Verified.\n\n",
                     xvc_dx_img.from_xvc_package ? 1 : 0,
                     static_cast<unsigned long long>(reinterpret_cast<uint64_t>(xvc_pe_dev)),
                     static_cast<unsigned long long>(reinterpret_cast<uint64_t>(xvc_pe_fac)));
        // Pass explicit 16-byte COM IID GUID structs (IDXGIFactory1 & ID3D12Device) as riid
        struct GuestGuid {
            uint32_t data1;
            uint16_t data2;
            uint16_t data3;
            uint8_t  data4[8];
        };
        static_assert(sizeof(GuestGuid) == 16U);
        // IID_IDXGIFactory1: {770AAE78-F26F-4DBA-A829-253C83D1B387}
        constexpr GuestGuid kIidDxgiFactory1{0x770AAE78U, 0xF26FU, 0x4DBAU, {0xA8U, 0x29U, 0x25U, 0x3CU, 0x83U, 0xD1U, 0xB3U, 0x87U}};
        // IID_ID3D12Device: {189819F1-1DB6-4B57-BE54-1821339B85F7}
        constexpr GuestGuid kIidD3D12Device{0x189819F1U, 0x1DB6U, 0x4B57U, {0xBEU, 0x54U, 0x18U, 0x21U, 0x33U, 0x9BU, 0x85U, 0xF7U}};
        using FnCreateFactory2Guid = int32_t (__attribute__((ms_abi)) *)(uint32_t, const void*, void**);
        using FnD3D12CreateDeviceGuid = int32_t (__attribute__((ms_abi)) *)(void*, const void*, const void*, void**);
        void* guid_fac1 = nullptr;
        void* guid_fac2 = nullptr;
        void* guid_dev  = nullptr;
        assert(reinterpret_cast<FnCreateFactory1>(reinterpret_cast<uintptr_t>(&scarlett::cpu::Hle_CreateDXGIFactory1))(&kIidDxgiFactory1, &guid_fac1) == 0);
        assert(guid_fac1 != nullptr);
        assert(reinterpret_cast<FnCreateFactory2Guid>(reinterpret_cast<uintptr_t>(&scarlett::cpu::Hle_CreateDXGIFactory2))(0U, &kIidDxgiFactory1, &guid_fac2) == 0);
        assert(guid_fac2 != nullptr);
        assert(reinterpret_cast<FnD3D12CreateDeviceGuid>(reinterpret_cast<uintptr_t>(&scarlett::cpu::Hle_D3D12CreateDevice))(nullptr, nullptr, &kIidD3D12Device, &guid_dev) == 0);
        assert(guid_dev != nullptr);
        std::fprintf(stdout, "[TEST] Explicit riid GUID Structs (Fac1=0x%012llX, Fac2=0x%012llX, Dev=0x%012llX) Verified.\n\n",
                     static_cast<unsigned long long>(reinterpret_cast<uint64_t>(guid_fac1)),
                     static_cast<unsigned long long>(reinterpret_cast<uint64_t>(guid_fac2)),
                     static_cast<unsigned long long>(reinterpret_cast<uint64_t>(guid_dev)));
        // Pass explicit 16-byte GUID structs (IID_IDXGISwapChain & IID_IUnknown) to IDXGIFactory::CreateSwapChain and IDXGISwapChain::QueryInterface
        struct SwapChainGuid {
            uint32_t data1;
            uint16_t data2;
            uint16_t data3;
            uint8_t  data4[8];
        };
        static_assert(sizeof(SwapChainGuid) == 16U);
        // IID_IDXGISwapChain: {310D36A0-D2E7-4C0A-AA04-6A9D23B8886A}
        constexpr SwapChainGuid kIidIdxgiSwapChain{0x310D36A0U, 0xD2E7U, 0x4C0AU, {0xAAU, 0x04U, 0x6AU, 0x9DU, 0x23U, 0xB8U, 0x88U, 0x6AU}};
        // IID_IUnknown: {00000000-0000-0000-C000-000000000046}
        constexpr SwapChainGuid kIidIUnknown{0x00000000U, 0x0000U, 0x0000U, {0xC0U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x46U}};
        using FnQueryInterface = int32_t (__attribute__((ms_abi)) *)(void*, const void*, void**);
        void* guid_sc = nullptr;
        assert(reinterpret_cast<FnCreateSwapChain>(static_cast<uintptr_t>(dxgi_vtbl[10]))(dxgi_factory, cmd_queue, &kIidIdxgiSwapChain, &guid_sc) == 0);
        assert(guid_sc != nullptr);
        const auto* guid_sc_vtbl = *reinterpret_cast<const uint64_t* const*>(guid_sc);
        void* qi_obj = nullptr;
        assert(reinterpret_cast<FnQueryInterface>(static_cast<uintptr_t>(guid_sc_vtbl[0]))(guid_sc, &kIidIUnknown, &qi_obj) == 0);
        assert(qi_obj != nullptr);
        std::fprintf(stdout, "[TEST] Swapchain CreateSwapChain & QueryInterface riid GUIDs (SC=0x%012llX, QI=0x%012llX) Verified.\n\n",
                     static_cast<unsigned long long>(reinterpret_cast<uint64_t>(guid_sc)),
                     static_cast<unsigned long long>(reinterpret_cast<uint64_t>(qi_obj)));
        using FnCreateDevice = int32_t (__attribute__((ms_abi)) *)(void*, uint32_t, const void*, void**);
        assert(reinterpret_cast<FnCreateDevice>(reinterpret_cast<uintptr_t>(&scarlett::cpu::HleMsAbi_D3D12XboxCreateDevice))(nullptr, 0U, nullptr, &d3d12_dev) == 0);
        assert(d3d12_dev != nullptr);
        assert(guest_thread.stats().hle_create_d3d12_device_calls == 4U);
        std::fprintf(stdout, "[TEST] D3D12CreateDevice ms_abi Thunk (Dev=0x%012llX, Calls=%u) Verified.\n\n",
                     static_cast<unsigned long long>(static_cast<uintptr_t>(reinterpret_cast<uint64_t>(d3d12_dev))),
                     guest_thread.stats().hle_create_d3d12_device_calls);
        std::fprintf(stdout, "[TEST] CreateDXGIFactory1/2 ms_abi Thunks (Calls=%u) Verified.\n\n",
                     guest_thread.stats().hle_create_dxgi_factory_calls);
        assert(guest_thread.stats().com_swapchain_present_calls == 2U);
        assert(gx12_ctx.GetPresentCount() == 4ULL);
        std::fprintf(stdout, "[TEST] IDXGIFactory::CreateSwapChain ms_abi Thunk (Presents=%llu, FactoryCalls=%u) Verified.\n\n",
                     static_cast<unsigned long long>(gx12_ctx.GetPresentCount()),
                     guest_thread.stats().com_factory_create_swapchain_calls);
        std::fprintf(stdout, "[TEST] IDXGISwapChain::Present ms_abi Thunk (Presents=%llu, Calls=%u) Verified.\n\n",
                     static_cast<unsigned long long>(gx12_ctx.GetPresentCount()),
                     guest_thread.stats().com_swapchain_present_calls);
        assert(gx12_ctx.GetFramePacingWaits() == 4ULL);
        assert(gx12_ctx.GetCurrentFrameIndex() == 1U);
        assert(gx12_ctx.GetCurrentFrameIndex() == 1U);
        std::fprintf(stdout, "[TEST] Swapchain Present & Frame Pacing (Presents=%llu, Waits=%llu, FrameIdx=%u) Verified.\n\n", static_cast<unsigned long long>(gx12_ctx.GetPresentCount()), static_cast<unsigned long long>(gx12_ctx.GetFramePacingWaits()), gx12_ctx.GetCurrentFrameIndex());
        std::fprintf(stdout, "[TEST] Multi-Frame Fence (F1=77 -> F2=120/155) + Allocator/CmdList Reset Verified.\n\n");

        std::fprintf(stdout, "[DBG] post-SetEventOnCompletion\n");
        std::fprintf(stdout, "[DBG] barrier_calls=%u\n", guest_thread.stats().com_resource_barrier_calls); assert(guest_thread.stats().com_resource_barrier_calls == 1U);
        std::fprintf(stdout, "[DBG] barrier_type=%u\n", guest_thread.stats().last_barrier_type); assert(guest_thread.stats().last_barrier_type == 0U);
        const uint64_t d_vtbl_addr = *reinterpret_cast<const uint64_t*>(dst_buf); const auto* d_vtbl_raw = reinterpret_cast<const uint64_t*>(d_vtbl_addr); std::fprintf(stdout, "[DBG] dst_buf=0x%llx d_vtbl=0x%llx [11]=0x%llx\n", (unsigned long long)(uintptr_t)dst_buf, (unsigned long long)d_vtbl_addr, (unsigned long long)d_vtbl_raw[11]); const uint64_t expected_va = reinterpret_cast<FnGetGpuVa>(static_cast<uintptr_t>(d_vtbl_raw[11]))(dst_buf); std::fprintf(stdout, "[DBG] barrier_va=0x%llx expected=0x%llx\n", (unsigned long long)guest_thread.stats().last_barrier_resource_va, (unsigned long long)expected_va); assert(guest_thread.stats().last_barrier_resource_va == expected_va);
        std::fprintf(stdout, "[TEST] D3D12X ms_abi ResourceBarrier (ResVA=0x%012llX) Verified.\n\n", static_cast<unsigned long long>(guest_thread.stats().last_barrier_resource_va));
    }
    std::fprintf(stdout, "[DBG] inner scope done\n");
    std::fprintf(stdout, "=== ALL MASTER RUNTIME INTEGRATION CHECKS PASSED ===\n");
    return 0;
}
