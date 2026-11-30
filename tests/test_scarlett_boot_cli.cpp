#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace {

struct PatchRef {
    size_t   disp_offset;
    uint32_t target_rva;
    uint32_t next_ip_rva;
};

// Synthesizes a minimal x86-64 ms_abi PE32+ executable calling:
//   1. xgameruntime.dll!XUserGetId
//   2. xgameruntime.dll!XGameSaveInitializeProvider (+ XGameSaveCloseProvider)
//   3. d3d12_x.dll!D3D12XboxCreateDevice
//   4. dxgi.dll!CreateDXGIFactory1 -> CreateSwapChain (vtbl[10]) -> Present (vtbl[8])
std::vector<uint8_t> BuildBootCliSmokePe32Plus() {
    constexpr uint32_t kHeaderSize = 0x200U;
    constexpr uint32_t kTextRva    = 0x1000U;
    constexpr uint32_t kRdataRva   = 0x2000U;
    constexpr uint32_t kSecSize    = 0x400U;

    std::vector<uint8_t> img(kHeaderSize + kSecSize * 2U, 0U);
    auto w16 = [&](size_t off, uint16_t v) { std::memcpy(img.data() + off, &v, sizeof(v)); };
    auto w32 = [&](size_t off, uint32_t v) { std::memcpy(img.data() + off, &v, sizeof(v)); };
    auto w64 = [&](size_t off, uint64_t v) { std::memcpy(img.data() + off, &v, sizeof(v)); };

    // DOS + PE32+ headers (3 section headers? No, 2 sections: .text and .rdata)
    w16(0x00, 0x5A4DU);
    w32(0x3C, 0x80U);
    w32(0x80, 0x00004550U); // PE\0\0
    w16(0x84, 0x8664U);     // AMD64
    w16(0x86, 2U);          // 2 sections
    w16(0x94, 0x00F0U);     // SizeOfOptionalHeader

    constexpr size_t kOpt = 0x98U;
    w16(kOpt + 0x00, 0x020BU);                 // PE32+
    w32(kOpt + 0x10, kTextRva);                // AddressOfEntryPoint
    w64(kOpt + 0x18, 0x0000000140000000ULL);   // ImageBase
    w32(kOpt + 0x20, 0x1000U);                 // SectionAlignment
    w32(kOpt + 0x24, 0x200U);                  // FileAlignment
    w32(kOpt + 0x38, 0x4000U);                 // SizeOfImage
    w32(kOpt + 0x3C, kHeaderSize);             // SizeOfHeaders
    w32(kOpt + 0x5C, 16U);                     // NumberOfRvaAndSizes
    // Import directory at .rdata + 0x00 (4 descriptors: xgameruntime, d3d12_x, dxgi, null)
    w32(kOpt + 0x78, kRdataRva);
    w32(kOpt + 0x7C, 80U);

    // .text
    constexpr size_t kSec0 = 0x188U;
    std::memcpy(img.data() + kSec0, ".text", 5);
    w32(kSec0 + 0x08, kSecSize);
    w32(kSec0 + 0x0C, kTextRva);
    w32(kSec0 + 0x10, kSecSize);
    w32(kSec0 + 0x14, kHeaderSize);
    w32(kSec0 + 0x24, 0x60000020U);

    // .rdata
    constexpr size_t kSec1 = 0x1B0U;
    std::memcpy(img.data() + kSec1, ".rdata", 6);
    w32(kSec1 + 0x08, kSecSize);
    w32(kSec1 + 0x0C, kRdataRva);
    w32(kSec1 + 0x10, kSecSize);
    w32(kSec1 + 0x14, kHeaderSize + kSecSize);
    w32(kSec1 + 0x24, 0x40000040U);

    // Lay out .rdata:
    //   +0x00..0x4F: 4 IMAGE_IMPORT_DESCRIPTORs (3 DLLs + null)
    //   +0x60..0x7F: IAT for xgameruntime.dll (XUserGetId, XGameSaveInitializeProvider, XGameSaveCloseProvider, null)
    //   +0x80..0x8F: IAT for d3d12_x.dll (D3D12XboxCreateDevice, null)
    //   +0x90..0x9F: IAT for dxgi.dll (CreateDXGIFactory1, null)
    //   +0xB0..     : DLL names, Hint/Name entries, and SCID string
    constexpr size_t kRd = kHeaderSize + kSecSize;

    // Descriptor 0: xgameruntime.dll
    w32(kRd + 0x00, kRdataRva + 0x60U);
    w32(kRd + 0x0C, kRdataRva + 0xB0U);
    w32(kRd + 0x10, kRdataRva + 0x60U);

    // Descriptor 1: d3d12_x.dll
    w32(kRd + 0x14, kRdataRva + 0x80U);
    w32(kRd + 0x20, kRdataRva + 0xC4U);
    w32(kRd + 0x24, kRdataRva + 0x80U);

    // Descriptor 2: dxgi.dll
    w32(kRd + 0x28, kRdataRva + 0x90U);
    w32(kRd + 0x34, kRdataRva + 0xD4U);
    w32(kRd + 0x38, kRdataRva + 0x90U);

    std::memcpy(img.data() + kRd + 0xB0, "xgameruntime.dll", 17);
    std::memcpy(img.data() + kRd + 0xC4, "d3d12_x.dll", 12);
    std::memcpy(img.data() + kRd + 0xD4, "dxgi.dll", 9);

    auto write_hint_name = [&](uint32_t rd_off, const char* name) -> uint32_t {
        w16(kRd + rd_off, 0U);
        std::memcpy(img.data() + kRd + rd_off + 2U, name, std::strlen(name) + 1U);
        return kRdataRva + rd_off;
    };

    const uint32_t hn_xuser_get_id    = write_hint_name(0xE0U, "XUserGetId");
    const uint32_t hn_gs_init         = write_hint_name(0xF0U, "XGameSaveInitializeProvider");
    const uint32_t hn_gs_close        = write_hint_name(0x110U, "XGameSaveCloseProvider");
    const uint32_t hn_d3d12x_create   = write_hint_name(0x130U, "D3D12XboxCreateDevice");
    const uint32_t hn_dxgi_factory    = write_hint_name(0x150U, "CreateDXGIFactory1");

    constexpr uint32_t kScidRdOff = 0x170U;
    std::memcpy(img.data() + kRd + kScidRdOff, "SCARLETT-BOOT-CLI", 18);
    const uint32_t scid_rva = kRdataRva + kScidRdOff;

    // Populate IAT / ILT slots
    w64(kRd + 0x60U, hn_xuser_get_id);
    w64(kRd + 0x68U, hn_gs_init);
    w64(kRd + 0x70U, hn_gs_close);
    w64(kRd + 0x80U, hn_d3d12x_create);
    w64(kRd + 0x90U, hn_dxgi_factory);

    constexpr uint32_t iat_xuser_get_id  = kRdataRva + 0x60U;
    constexpr uint32_t iat_gs_init       = kRdataRva + 0x68U;
    constexpr uint32_t iat_gs_close      = kRdataRva + 0x70U;
    constexpr uint32_t iat_d3d12x_create = kRdataRva + 0x80U;
    constexpr uint32_t iat_dxgi_factory  = kRdataRva + 0x90U;

    // Emit x86-64 ms_abi GuestMain in .text
    std::vector<uint8_t> code;
    std::vector<PatchRef> abs_disp_patches;
    std::vector<size_t> fail_branch_patches;

    auto emit = [&](std::initializer_list<uint8_t> bytes) {
        code.insert(code.end(), bytes);
    };
    auto emit_rip_ref = [&](uint32_t target_rva) {
        const size_t disp_off = code.size();
        emit({0, 0, 0, 0});
        abs_disp_patches.push_back(PatchRef{
            .disp_offset = disp_off,
            .target_rva  = target_rva,
            .next_ip_rva = kTextRva + static_cast<uint32_t>(code.size())
        });
    };
    auto emit_jcc_fail = [&](uint8_t opcode2) {
        emit({0x0F, opcode2});
        fail_branch_patches.push_back(code.size());
        emit({0, 0, 0, 0});
    };

    // sub rsp, 0x58
    emit({0x48, 0x83, 0xEC, 0x58});

    // 1. XUserGetId(1, &xuid @ [rsp+0x20])
    emit({0xB9, 0x01, 0x00, 0x00, 0x00});       // mov ecx, 1
    emit({0x48, 0x8D, 0x54, 0x24, 0x20});       // lea rdx, [rsp+0x20]
    emit({0xFF, 0x15}); emit_rip_ref(iat_xuser_get_id);
    emit({0x85, 0xC0}); emit_jcc_fail(0x88);    // test eax, eax; js fail
    emit({0x48, 0x83, 0x7C, 0x24, 0x20, 0x00}); // cmp qword [rsp+0x20], 0
    emit_jcc_fail(0x84);                        // je fail

    // 2. XGameSaveInitializeProvider(nullptr, "SCARLETT-BOOT-CLI", 0, &provider @ [rsp+0x28])
    emit({0x31, 0xC9});                         // xor ecx, ecx
    emit({0x48, 0x8D, 0x15}); emit_rip_ref(scid_rva); // lea rdx, [rip+scid]
    emit({0x45, 0x31, 0xC0});                   // xor r8d, r8d
    emit({0x4C, 0x8D, 0x4C, 0x24, 0x28});       // lea r9, [rsp+0x28]
    emit({0xFF, 0x15}); emit_rip_ref(iat_gs_init);
    emit({0x85, 0xC0}); emit_jcc_fail(0x88);    // test eax, eax; js fail
    emit({0x48, 0x8B, 0x4C, 0x24, 0x28});       // mov rcx, [rsp+0x28]
    emit({0x48, 0x85, 0xC9}); emit_jcc_fail(0x84); // test rcx, rcx; jz fail
    emit({0xFF, 0x15}); emit_rip_ref(iat_gs_close); // XGameSaveCloseProvider(provider)

    // 3. D3D12XboxCreateDevice(nullptr, nullptr, nullptr, &device @ [rsp+0x30])
    emit({0x31, 0xC9});                         // xor ecx, ecx
    emit({0x31, 0xD2});                         // xor edx, edx
    emit({0x45, 0x31, 0xC0});                   // xor r8d, r8d
    emit({0x4C, 0x8D, 0x4C, 0x24, 0x30});       // lea r9, [rsp+0x30]
    emit({0xFF, 0x15}); emit_rip_ref(iat_d3d12x_create);
    emit({0x85, 0xC0}); emit_jcc_fail(0x88);    // test eax, eax; js fail
    emit({0x48, 0x83, 0x7C, 0x24, 0x30, 0x00}); // cmp qword [rsp+0x30], 0
    emit_jcc_fail(0x84);                        // je fail

    // 4. CreateDXGIFactory1(nullptr, &factory @ [rsp+0x38]) -> CreateSwapChain -> Present
    emit({0x31, 0xC9});                         // xor ecx, ecx
    emit({0x48, 0x8D, 0x54, 0x24, 0x38});       // lea rdx, [rsp+0x38]
    emit({0xFF, 0x15}); emit_rip_ref(iat_dxgi_factory);
    emit({0x85, 0xC0}); emit_jcc_fail(0x88);    // test eax, eax; js fail

    emit({0x48, 0x8B, 0x4C, 0x24, 0x38});       // mov rcx, [rsp+0x38] (factory)
    emit({0x48, 0x8B, 0x54, 0x24, 0x30});       // mov rdx, [rsp+0x30] (device)
    emit({0x45, 0x31, 0xC0});                   // xor r8d, r8d (desc = nullptr)
    emit({0x4C, 0x8D, 0x4C, 0x24, 0x40});       // lea r9, [rsp+0x40] (&swapchain)
    emit({0x48, 0x8B, 0x01});                   // mov rax, [rcx]
    emit({0xFF, 0x50, 0x50});                   // call qword [rax+0x50] (vtbl[10] CreateSwapChain)
    emit({0x85, 0xC0}); emit_jcc_fail(0x88);    // test eax, eax; js fail

    emit({0x48, 0x8B, 0x4C, 0x24, 0x40});       // mov rcx, [rsp+0x40] (swapchain)
    emit({0x48, 0x85, 0xC9}); emit_jcc_fail(0x84); // test rcx, rcx; jz fail
    emit({0xBA, 0x01, 0x00, 0x00, 0x00});       // mov edx, 1 (SyncInterval)
    emit({0x45, 0x31, 0xC0});                   // xor r8d, r8d (Flags)
    emit({0x48, 0x8B, 0x01});                   // mov rax, [rcx]
    emit({0xFF, 0x50, 0x40});                   // call qword [rax+0x40] (vtbl[8] Present)
    emit({0x85, 0xC0}); emit_jcc_fail(0x88);    // test eax, eax; js fail

    // Success path: return 0
    emit({0x31, 0xC0});                         // xor eax, eax
    emit({0x48, 0x83, 0xC4, 0x58});             // add rsp, 0x58
    emit({0xC3});                               // ret

    // Fail path: return 1
    const uint32_t fail_rva = kTextRva + static_cast<uint32_t>(code.size());
    emit({0xB8, 0x01, 0x00, 0x00, 0x00});       // mov eax, 1
    emit({0x48, 0x83, 0xC4, 0x58});             // add rsp, 0x58
    emit({0xC3});                               // ret

    for (const auto& p : abs_disp_patches) {
        const int32_t disp = static_cast<int32_t>(p.target_rva) - static_cast<int32_t>(p.next_ip_rva);
        std::memcpy(code.data() + p.disp_offset, &disp, sizeof(disp));
    }
    for (size_t off : fail_branch_patches) {
        const uint32_t next_ip_rva = kTextRva + static_cast<uint32_t>(off + 4U);
        const int32_t rel = static_cast<int32_t>(fail_rva) - static_cast<int32_t>(next_ip_rva);
        std::memcpy(code.data() + off, &rel, sizeof(rel));
    }

    assert(code.size() <= kSecSize);
    std::memcpy(img.data() + kHeaderSize, code.data(), code.size());
    return img;
}

int RunHeadlessScarlettBoot(const std::filesystem::path& boot_bin, const std::filesystem::path& pe_path) {
    const pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        setenv("SDL_VIDEODRIVER", "dummy", 1);
        const std::string boot_str = boot_bin.string();
        const std::string pe_str   = pe_path.string();
        char* const args[] = {
            const_cast<char*>(boot_str.c_str()),
            const_cast<char*>(pe_str.c_str()),
            nullptr
        };
        execv(boot_str.c_str(), args);
        _exit(127);
    }

    int status = 0;
    const pid_t w = waitpid(pid, &status, 0);
    assert(w == pid);
    assert(WIFEXITED(status));
    return WEXITSTATUS(status);
}

} // namespace

int main(int argc, char** argv) {
    const std::filesystem::path self_dir =
        std::filesystem::absolute(argc > 0 ? argv[0] : ".").parent_path();
    const std::filesystem::path boot_bin = self_dir / "scarlett_boot";
    assert(std::filesystem::exists(boot_bin));

    const std::filesystem::path tmp_dir =
        std::filesystem::temp_directory_path() / ("scarlett_boot_cli_" + std::to_string(getpid()));
    std::filesystem::remove_all(tmp_dir);
    std::filesystem::create_directories(tmp_dir);

    // 1. Run synthesized minimal x86-64 ms_abi PE32+ binary through scarlett_boot headlessly
    const std::filesystem::path synth_pe = tmp_dir / "boot_cli_smoke.exe";
    {
        const auto pe_bytes = BuildBootCliSmokePe32Plus();
        std::ofstream out(synth_pe, std::ios::binary | std::ios::trunc);
        assert(out.good());
        out.write(reinterpret_cast<const char*>(pe_bytes.data()),
                  static_cast<std::streamsize>(pe_bytes.size()));
        assert(out.good());
    }

    const int synth_rc = RunHeadlessScarlettBoot(boot_bin, synth_pe);
    assert(synth_rc == 0);
    assert(std::filesystem::exists(tmp_dir / "_title_scratch"));
    assert(std::filesystem::exists(tmp_dir / "_system_shared"));

    // 2. Test launching a game directory with MicrosoftGame.config + Content/ directory
    {
        const std::filesystem::path pkg_dir = tmp_dir / "DirPackageGame";
        const std::filesystem::path content_dir = pkg_dir / "Content";
        std::filesystem::create_directories(content_dir);
        const std::filesystem::path content_exe = content_dir / "GameTitle.exe";
        {
            const auto pe_bytes = BuildBootCliSmokePe32Plus();
            std::ofstream out(content_exe, std::ios::binary | std::ios::trunc);
            assert(out.good());
            out.write(reinterpret_cast<const char*>(pe_bytes.data()),
                      static_cast<std::streamsize>(pe_bytes.size()));
            assert(out.good());
        }
        {
            std::ofstream cfg(pkg_dir / "MicrosoftGame.config", std::ios::binary | std::ios::trunc);
            cfg << "<Game><ExecutableList><Executable Name=\"Content\\GameTitle.exe\"/></ExecutableList></Game>\n";
            assert(cfg.good());
        }
        const int dir_rc = RunHeadlessScarlettBoot(boot_bin, pkg_dir);
        assert(dir_rc == 0);
        assert(std::filesystem::exists(pkg_dir / "_title_scratch"));
        assert(std::filesystem::exists(pkg_dir / "_system_shared"));
    }

    // 3. Test launching an msft-xvd (.xvc) wrapped package
    {
        const std::filesystem::path xvc_dir = tmp_dir / "XvcPackage";
        std::filesystem::create_directories(xvc_dir);
        const std::filesystem::path xvc_path = xvc_dir / "boot_smoke.xvc";
        const auto pe_bytes = BuildBootCliSmokePe32Plus();
        std::vector<uint8_t> xvc_blob(0x1000U + pe_bytes.size(), 0U);
        std::memcpy(xvc_blob.data() + 0x200U, "msft-xvd", 8U);
        std::memcpy(xvc_blob.data() + 0x1000U, pe_bytes.data(), pe_bytes.size());
        {
            std::ofstream out(xvc_path, std::ios::binary | std::ios::trunc);
            assert(out.good());
            out.write(reinterpret_cast<const char*>(xvc_blob.data()),
                      static_cast<std::streamsize>(xvc_blob.size()));
            assert(out.good());
        }
        const int xvc_rc = RunHeadlessScarlettBoot(boot_bin, xvc_path);
        assert(xvc_rc == 0);
    }

    // 4. Also run compiled Clang/LLD guest_pe_smoke.exe through scarlett_boot if present
    const std::filesystem::path compiled_pe = self_dir / "guest_pe_smoke.exe";
    if (std::filesystem::exists(compiled_pe)) {
        const std::filesystem::path copied_pe = tmp_dir / "guest_pe_smoke.exe";
        std::filesystem::copy_file(compiled_pe, copied_pe, std::filesystem::copy_options::overwrite_existing);
        const int compiled_rc = RunHeadlessScarlettBoot(boot_bin, copied_pe);
        assert(compiled_rc == 0);
        assert(std::filesystem::exists(tmp_dir / "_title_scratch" / "save.dat"));
    }

    std::filesystem::remove_all(tmp_dir);
    std::fprintf(stdout, "[TEST] scarlett_boot headless CLI launch smoke test Passed (ExitCode=0).\n");
    return 0;
}
