// Host C++20 unit tests for OpenBros M0 foundation:
//   - GuestArena (4 GiB arena_base, null-guard protection, built-in 4 GB LAA headroom)
//   - Pe32Image (PE32 parsing, IAT/Export/.reloc .text seed extraction, SteamStub/.bind rejection)
//   - CpuState (32-bit GPR + SSE2 + x87 FPU stack + arena_base offsets)
//   - Teb32 (FS:[0] SEH chain, PEB, TLS slots, Get/SetLastError)
//   - Runtime (32-bit VA dispatch, cdecl/stdcall import thunks, FS segment hook, CPUID)
//   - OverlayVfs (case-insensitive install/user overlay for C:\BattleBrothers)
//   - NullAudioDevice (stereo float frame submission)

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "obs/audio/aaudio_device.h"
#include "obs/platform/log.h"
#include "obs/platform/vfs.h"
#include "obs/recomp/cpu_state.h"
#include "obs/recomp/guest_arena.h"
#include "obs/recomp/pe32_image.h"
#include "obs/recomp/runtime.h"
#include "obs/recomp/teb32.h"
#include "synthetic_pe32.h"

namespace {

using obs::test::make_synthetic_pe32;
using obs::test::put32;

int g_failures = 0;

void check(bool cond, const char* expr, int line) {
    if (!cond) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, expr);
        ++g_failures;
    }
}

#define CHECK(x) check(static_cast<bool>(x), #x, __LINE__)

void test_guest_arena() {
    obs::recomp::GuestArena arena;
    std::string err;
    CHECK(arena.init(&err));
    CHECK(arena.is_initialized());
    CHECK(arena.base_address() != 0U);

    // Null guard rejected.
    CHECK(arena.guest_ptr(0x00000000U) == nullptr);
    CHECK(arena.guest_ptr(0x0000FFFFU) == nullptr);
    CHECK(!arena.commit_range(0x00001000U, 0x1000U, &err));

    // Preferred PE32 base 0x00400000 commits and reads/writes cleanly.
    CHECK(arena.commit_range(0x00400000U, 0x10000U, &err));
    CHECK(arena.write<std::uint32_t>(0x00400100U, 0xDEADBEEFU));
    CHECK(arena.read<std::uint32_t>(0x00400100U) == 0xDEADBEEFU);

    // Built-in 4 GB LAA headroom: commit above 2 GiB (`0x90000000`) and 3 GiB (`0xC0000000`).
    CHECK(arena.commit_range(0x90000000U, 0x10000U, &err));
    CHECK(arena.write<std::uint64_t>(0x90000008U, 0x0123456789ABCDEFULL));
    CHECK(arena.read<std::uint64_t>(0x90000008U) == 0x0123456789ABCDEFULL);

    CHECK(arena.commit_range(0xC0000000U, 0x10000U, &err));
    const char msg[] = "BattleBrothers";
    std::memcpy(arena.guest_ptr(0xC0000020U), msg, sizeof(msg));
    CHECK(arena.read_cstr(0xC0000020U) == "BattleBrothers");
}

void test_pe32_parser_and_drm_guard() {
    std::string err;
    {
        const auto clean = make_synthetic_pe32(/*add_bind=*/false, /*high_entropy=*/false);
        obs::recomp::Pe32Image img;
        CHECK(obs::recomp::parse_pe32(clean.data(), clean.size(), img, &err));
        CHECK(img.machine == 0x014CU);
        CHECK(img.linker_major == 14U);
        CHECK(img.is_large_address_aware());
        CHECK(img.entry_rva == 0x1000U);
        CHECK(img.reloc_text_targets.size() == 1U);
        CHECK(img.reloc_text_targets[0] == 0x1040U);
        CHECK(obs::recomp::validate_unencrypted_pe32(clean.data(), clean.size(), img, &err));
    }
    {
        const auto steamstub = make_synthetic_pe32(/*add_bind=*/true, /*high_entropy=*/false);
        obs::recomp::Pe32Image img;
        CHECK(obs::recomp::parse_pe32(steamstub.data(), steamstub.size(), img, &err));
        CHECK(!obs::recomp::validate_unencrypted_pe32(steamstub.data(), steamstub.size(), img, &err));
        CHECK(err.find("SteamStub") != std::string::npos);
    }
    {
        const auto encrypted = make_synthetic_pe32(/*add_bind=*/false, /*high_entropy=*/true);
        obs::recomp::Pe32Image img;
        CHECK(obs::recomp::parse_pe32(encrypted.data(), encrypted.size(), img, &err));
        CHECK(!obs::recomp::validate_unencrypted_pe32(encrypted.data(), encrypted.size(), img, &err));

        CHECK(err.find("Encrypted") != std::string::npos);

        // An entry point outside `.text` is how wrapped executables start.
        auto wrapped = make_synthetic_pe32(false, false);
        put32(wrapped, 0x98U + 16U, 0x2000U);
        obs::recomp::Pe32Image wimg;
        CHECK(!obs::recomp::parse_pe32(wrapped.data(), wrapped.size(), wimg, &err) ||
              !obs::recomp::validate_unencrypted_pe32(wrapped.data(), wrapped.size(), wimg, &err));

        // A relocation directory whose end wraps around 32 bits must be refused, not read.
        auto wrap = make_synthetic_pe32(false, false);
        put32(wrap, 0x98U + 96U + 5U * 8U, 0xFFFFFFF0U);
        put32(wrap, 0x98U + 96U + 5U * 8U + 4U, 0x20U);
        obs::recomp::Pe32Image rimg;
        std::vector<std::uint8_t> rmapped;
        CHECK(!obs::recomp::parse_pe32(wrap.data(), wrap.size(), rimg, &err) ||
              !obs::recomp::map_pe32_image(wrap.data(), wrap.size(), rimg, 0x00500000U, rmapped, &err));
    }
}

void test_cpu_fpu_and_teb32_and_runtime() {
    obs::recomp::GuestArena arena;
    CHECK(arena.init());

    // x87 FPU stack push/pop.
    obs::recomp::CpuState cpu{};
    cpu.arena_base = arena.base_address();
    obs::recomp::fpu_push(cpu, 3.5);
    obs::recomp::fpu_push(cpu, 2.25);
    CHECK(std::fabs(obs::recomp::fpu_st_ref(cpu, 0) - 2.25) < 1e-12);
    CHECK(std::fabs(obs::recomp::fpu_st_ref(cpu, 1) - 3.5) < 1e-12);
    CHECK(std::fabs(obs::recomp::fpu_pop(cpu) - 2.25) < 1e-12);
    CHECK(std::fabs(obs::recomp::fpu_pop(cpu) - 3.5) < 1e-12);

    // 32-bit TEB (`FS:[0]`) + PEB + TLS + LastError.
    obs::recomp::teb32::ProcessEnv32 env(arena);
    obs::recomp::teb32::ThreadEnv32 t{};
    CHECK(env.init(0x00400000U));
    CHECK(env.create_thread(0x00200000U, 0x001F0000U, t));
    CHECK(arena.read<std::uint32_t>(t.teb_va + obs::recomp::teb32::tebo::seh_head) ==
          obs::recomp::teb32::kSehChainEnd);
    CHECK(arena.read<std::uint32_t>(t.teb_va + obs::recomp::teb32::tebo::self) == t.teb_va);
    CHECK(arena.read<std::uint32_t>(t.teb_va + obs::recomp::teb32::tebo::peb) == t.peb_va);

    const std::uint32_t slot = env.tls_alloc();
    CHECK(slot == 0U);
    CHECK(env.tls_set(t.teb_va, slot, 0x12345678U));
    CHECK(env.tls_get(t.teb_va, slot) == 0x12345678U);
    env.set_last_error(t.teb_va, 87U);
    CHECK(env.get_last_error(t.teb_va) == 87U);
    CHECK(env.tls_free(slot));

    // Runtime dispatch + stdcall import shim + FS segment lookup.
    obs::recomp::Runtime rt(arena);
    cpu.hooks = rt.hooks();
    cpu.teb = t.teb_va;
    const obs::recomp::GuestAddr stack = arena.alloc_region(0x10000U);
    CHECK(stack != 0U);
    cpu.gpr[4] = stack + 0x8000U;  // esp

    // Push stdcall(arg0=10, arg1=32) + return VA 0x00409999.
    cpu.gpr[4] -= 4U;
    arena.write<std::uint32_t>(cpu.gpr[4], 32U);
    cpu.gpr[4] -= 4U;
    arena.write<std::uint32_t>(cpu.gpr[4], 10U);
    cpu.gpr[4] -= 4U;
    arena.write<std::uint32_t>(cpu.gpr[4], 0x00409999U);

    rt.register_import(0x00603000U, [&](obs::recomp::CpuState& s, obs::recomp::GuestArena&) {
        const std::uint32_t a = rt.stack_arg32(s, 0U);
        const std::uint32_t b = rt.stack_arg32(s, 1U);
        s.gpr[0] = a + b;
        rt.return_from_import(s, 8U);  // stdcall cleans 8 bytes
    });

    cpu.hooks->import_call(&cpu, 0x00603000U);
    CHECK(cpu.gpr[0] == 42U);
    CHECK(cpu.eip == 0x00409999U);
    CHECK(cpu.gpr[4] == stack + 0x8000U);
    CHECK(cpu.hooks->segment_base(&cpu, obs::recomp::Runtime::kSegFs) == t.teb_va);
}

void test_vfs_and_audio() {
    obs::platform::MemoryVfs install;
    obs::platform::MemoryVfs user;
    CHECK(install.write_all("data\\data_001.dat", {1, 2, 3}));
    CHECK(install.write_all("data\\mod_hooks.zip", {4, 5}));
    obs::platform::OverlayVfs overlay(install, user);

    CHECK(overlay.exists("DATA/DATA_001.DAT"));
    auto bytes = overlay.read_all("data/data_001.dat");
    CHECK(bytes.has_value() && bytes->size() == 3U);

    CHECK(overlay.write_all("data/mod_legends.zip", {9, 9, 9, 9}));
    const auto entries = overlay.list_dir("data");
    CHECK(entries.size() == 3U);

    CHECK(overlay.remove_file("data/mod_hooks.zip"));
    CHECK(!overlay.exists("data/mod_hooks.zip"));

    obs::audio::NullAudioDevice dev;
    CHECK(dev.open({44100U, 2U, 512U}));
    const float frames[4] = {0.25f, -0.25f, 0.5f, -0.5f};
    CHECK(dev.submit_frames(frames));
    CHECK(dev.submitted_frames() == 2U);

    obs::platform::CaptureLog log;
    log.info("openbros M0 ready");
    CHECK(log.lines.size() == 1U);
}

}  // namespace

int main() {
    test_guest_arena();
    test_pe32_parser_and_drm_guard();
    test_cpu_fpu_and_teb32_and_runtime();
    test_vfs_and_audio();
    if (g_failures != 0) {
        std::fprintf(stderr, "pe32_arena_test: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("pe32_arena_test: ALL PASSED\n");
    return 0;
}
