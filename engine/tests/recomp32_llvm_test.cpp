// M1 End-to-End PE32 Multi-Image Differential Parity Test:
//   1. Maps `corpus32.exe` at 0x00400000 and rebases `corpus32_dll.dll` from 0x10000000 -> 0x10100000
//      inside `GuestArena` (4 GiB `arena_base` + `UXTW` addressing).
//   2. Resolves `corpus32.exe`'s IAT imports directly to `corpus32_dll.dll`'s rebased exported VAs.
//   3. Discovers all functions in both images via PDB-less `collect_function_entries32` + `Discoverer32`.
//   4. Lifts both images with `Pe32Translator` (LLVM 18 `-O2`) -> embedded `lld` `.so` -> `LoadedCode`.
//   5. Executes `corpus_entry` in `GuestArena` and verifies bit-exact parity across integer/switch,
//      x87 FPU, SSE2, string ops, and cross-DLL cdecl/stdcall calls.

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include "code_loader.h"
#include "discover32.h"
#include "lift32.h"
#include "obs/recomp/cpu_state.h"
#include "obs/recomp/guest_arena.h"
#include "obs/recomp/pe32_image.h"
#include "obs/recomp/runtime.h"

namespace {

int g_failures = 0;

void check(bool cond, const char* expr, int line) {
    if (!cond) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, expr);
        ++g_failures;
    }
}

#define CHECK(x) check(static_cast<bool>(x), #x, __LINE__)

bool read_file(const std::string& path, std::vector<std::uint8_t>& out) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return false;
    const auto sz = f.tellg();
    if (sz <= 0) return false;
    out.resize(static_cast<std::size_t>(sz));
    f.seekg(0);
    return static_cast<bool>(f.read(reinterpret_cast<char*>(out.data()), sz));
}

bool write_file(const std::string& path, const std::vector<char>& bytes) {
    std::ofstream f(path, std::ios::binary);
    if (!f) return false;
    f.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    return static_cast<bool>(f);
}

struct CorpusReport {
    std::uint32_t int_result = 0;
    std::uint32_t x87_result = 0;
    std::uint32_t sse_result = 0;
    std::uint32_t str_result = 0;
    std::uint32_t dll_cdecl_result = 0;
    std::int32_t dll_stdcall_result = 0;
    std::uint32_t edge_result = 0;
};

// Native C++ reference computation matching `engine/tests/recomp_corpus32/*.c` bit-for-bit.
std::uint32_t ref_int_suite() {
    auto sw = [](std::uint32_t op, std::int32_t a, std::int32_t b) -> std::int32_t {
        switch (op) {
            case 0: return a + b;
            case 1: return a - b;
            case 2: return a * b;
            case 3: return b != 0 ? a / b : -1;
            case 4: return b != 0 ? a % b : -2;
            case 5: return a ^ b;
            case 6: return (a << (b & 7)) | static_cast<std::int32_t>(static_cast<std::uint32_t>(a) >> (32 - (b & 7)));
            case 7: return (a < b) ? (a * 3) : (b * 5);
            case 8: return (a & 0xFF00) >> 4;
            case 9: return (a | b) + 17;
            case 10: return ~(a ^ (b << 2));
            default: return 0x777;
        }
    };
    auto fib = [](auto&& self, std::int32_t n, std::int32_t acc) -> std::int32_t {
        if (n <= 1) return acc + n;
        return self(self, n - 1, acc) + self(self, n - 2, 0);
    };
    std::int32_t sum = 0;
    for (std::uint32_t op = 0; op <= 11; ++op) {
        sum += sw(op, 12345 + static_cast<std::int32_t>(op) * 7, 13 + static_cast<std::int32_t>(op & 3));
    }
    sum += fib(fib, 10, 5);
    return static_cast<std::uint32_t>(sum);
}

std::uint32_t ref_str_suite() {
    const char kSrc[] = "BattleBrothers32";
    std::uint32_t hash = 16u * 1000u;
    for (std::size_t i = 0; i < 16u; ++i) {
        hash += static_cast<std::uint8_t>(kSrc[i]);
    }
    hash += 0x55u;
    return hash;
}

}  // namespace

int main() {
#ifndef OPENBROS_RECOMP_CORPUS32_EXE
    std::printf("recomp32_llvm_test: OPENBROS_RECOMP_CORPUS32_EXE not configured; skipping\n");
    return 0;
#else
    const std::string exe_path = OPENBROS_RECOMP_CORPUS32_EXE;
    const std::string dll_path = OPENBROS_RECOMP_CORPUS32_DLL;
    std::vector<std::uint8_t> exe_file, dll_file;
    CHECK(read_file(exe_path, exe_file));
    CHECK(read_file(dll_path, dll_file));
    if (g_failures != 0) return 1;

    obs::recomp::Pe32Image exe_img, dll_img;
    std::string err;
    CHECK(obs::recomp::parse_pe32(exe_file.data(), exe_file.size(), exe_img, &err));
    CHECK(obs::recomp::validate_unencrypted_pe32(exe_file.data(), exe_file.size(), exe_img, &err));
    CHECK(obs::recomp::parse_pe32(dll_file.data(), dll_file.size(), dll_img, &err));
    CHECK(obs::recomp::validate_unencrypted_pe32(dll_file.data(), dll_file.size(), dll_img, &err));

    // Rebase `corpus32_dll.dll` from 0x10000000 -> 0x10100000 (tests multi-image `.reloc`).
    const std::uint32_t exe_base = exe_img.image_base;
    const std::uint32_t dll_base = 0x10100000U;

    std::vector<std::uint8_t> exe_mapped, dll_mapped;
    CHECK(obs::recomp::map_pe32_image(exe_file.data(), exe_file.size(), exe_img, exe_base, exe_mapped, &err));
    CHECK(obs::recomp::map_pe32_image(dll_file.data(), dll_file.size(), dll_img, dll_base, dll_mapped, &err));

    obs::recomp::GuestArena arena;
    CHECK(arena.init(&err));
    CHECK(arena.commit_range(exe_base, exe_mapped.size(), &err));
    CHECK(arena.commit_range(dll_base, dll_mapped.size(), &err));
    std::memcpy(arena.guest_ptr(exe_base), exe_mapped.data(), exe_mapped.size());
    std::memcpy(arena.guest_ptr(dll_base), dll_mapped.data(), dll_mapped.size());

    // Resolve `corpus32.exe` IAT slots for `corpus32_dll.dll` directly to rebased guest export VAs.
    std::unordered_map<std::string, std::uint32_t> dll_exports;
    for (const auto& exp : dll_img.exports) {
        dll_exports[exp.name] = dll_base + exp.rva;
    }
    for (const auto& imp : exe_img.imports) {
        auto it = dll_exports.find(imp.name);
        if (it != dll_exports.end()) {
            const std::uint32_t slot_va = exe_base + imp.iat_rva;
            CHECK(arena.write<std::uint32_t>(slot_va, it->second));
            // Also keep `exe_mapped` in sync for discovery if needed.
            std::memcpy(exe_mapped.data() + imp.iat_rva, &it->second, 4U);
        }
    }

    auto [exe_tlo, exe_thi] = obs::recomp::text_range32(exe_img, exe_base);
    auto [dll_tlo, dll_thi] = obs::recomp::text_range32(dll_img, dll_base);
    obs::recomp::ImageView32 exe_view(exe_mapped.data(), exe_base, exe_mapped.size(), exe_tlo, exe_thi);
    obs::recomp::ImageView32 dll_view(dll_mapped.data(), dll_base, dll_mapped.size(), dll_tlo, dll_thi);

    std::set<std::uint32_t> exe_interior;  // continuation addresses inside functions
    const auto exe_entries = obs::recomp::collect_function_entries32(exe_view, exe_img, exe_base, &exe_interior);
    const auto dll_entries = obs::recomp::collect_function_entries32(dll_view, dll_img, dll_base);
    std::printf("discovered: exe=%zu fns, dll=%zu fns\n", exe_entries.size(), dll_entries.size());
    CHECK(!exe_entries.empty());
    CHECK(!dll_entries.empty());

    // Leave IAT range 0 so `call dword ptr [iat_va]` reads the rebased DLL function pointer from
    // GuestArena and dispatches through `Runtime::hook_dispatch` into the translated DLL!
    obs::recomp::ImageInfo32 img_info{};
    img_info.base = exe_base;
    // Half of the code without memory ordering, half with it.
    img_info.single_thread = {{*std::next(exe_entries.begin(), static_cast<std::ptrdiff_t>(exe_entries.size() / 2U)),
                               exe_base + static_cast<std::uint32_t>(exe_mapped.size())}};
    obs::recomp::Pe32Translator tr(img_info);
    CHECK(tr.init_error().empty());

    std::vector<std::uint32_t> all_entries(exe_entries.begin(), exe_entries.end());

    all_entries.insert(all_entries.end(), exe_interior.begin(), exe_interior.end());
    all_entries.insert(all_entries.end(), dll_entries.begin(), dll_entries.end());
    tr.declare(all_entries);

    obs::recomp::Discoverer32 exe_disc(exe_view);
    std::set<std::uint32_t> exe_all = exe_entries;
    exe_all.insert(exe_interior.begin(), exe_interior.end());
    for (const std::uint32_t va : exe_all) {
        const auto fn = exe_disc.discover(va, exe_entries);
        std::string why;
        if (!tr.lift(fn, &why)) {
            std::fprintf(stderr, "exe lift failed @ 0x%08x: %s\n", va, why.c_str());
        }
    }
    obs::recomp::Discoverer32 dll_disc(dll_view);
    for (const std::uint32_t va : dll_entries) {
        const auto fn = dll_disc.discover(va, dll_entries);
        std::string why;
        if (!tr.lift(fn, &why)) {
            std::fprintf(stderr, "dll lift failed @ 0x%08x: %s\n", va, why.c_str());
        }
    }

    const auto rep = tr.report();
    std::printf("lifted: %zu / %zu functions (traps=%zu)\n", rep.lifted, rep.attempted, rep.traps);
    CHECK(rep.lifted == rep.attempted);

    std::vector<char> obj;
    obs::recomp::TranslateTimings timings{};
    CHECK(tr.emit_object(2, obj, &timings, &err));
    if (!err.empty()) std::fprintf(stderr, "emit_object error: %s\n", err.c_str());

    const auto tmp_dir = std::filesystem::temp_directory_path();
    const std::string obj_path = (tmp_dir / "openbros_corpus32.o").string();
    const std::string so_path = (tmp_dir / "openbros_corpus32.so").string();
    CHECK(write_file(obj_path, obj));

    std::string link_log;
    CHECK(obs::recomp::link_shared_object({obj_path}, so_path, &link_log));
    if (!link_log.empty()) std::fprintf(stderr, "lld: %s\n", link_log.c_str());

    obs::recomp::LoadedCode code;
    CHECK(code.load_file(so_path, &err));
    if (!err.empty()) std::fprintf(stderr, "dlopen: %s\n", err.c_str());

    const auto* table = static_cast<const obs::recomp::FnRow*>(code.symbol("obs_fn_table"));
    const auto* count = static_cast<const std::uint64_t*>(code.symbol("obs_fn_table_count"));
    CHECK(table != nullptr && count != nullptr && *count > 0U);

    obs::recomp::Runtime rt(arena);
    rt.add_table(table, static_cast<std::size_t>(*count));

    const obs::recomp::GuestAddr stack_base = arena.alloc_region(0x20000U, &err);
    const obs::recomp::GuestAddr out_va = arena.alloc_region(0x1000U, &err);
    CHECK(stack_base != 0U && out_va != 0U);

    obs::recomp::CpuState cpu{};
    cpu.arena_base = arena.base_address();
    cpu.hooks = rt.hooks();
    cpu.gpr[4] = stack_base + 0x18000U;  // esp

    // Push cdecl arg0 (`CorpusReport* out`) + sentinel return address 0x0040DEAD.
    cpu.gpr[4] -= 4U;
    arena.write<std::uint32_t>(cpu.gpr[4], out_va);
    cpu.gpr[4] -= 4U;
    arena.write<std::uint32_t>(cpu.gpr[4], 0x0040DEADU);

    const std::uint32_t entry_va = exe_base + exe_img.entry_rva;
    obs::recomp::GuestFn entry_fn = rt.find(entry_va);
    CHECK(entry_fn != nullptr);
    if (entry_fn != nullptr) {
        CHECK(rt.run_guest(cpu, entry_va, 0x0040DEADU));
    }

    CHECK(cpu.eip == 0x0040DEADU);
    const CorpusReport got = arena.read<CorpusReport>(out_va);
    const std::uint32_t want_int = ref_int_suite();
    const std::uint32_t want_x87 = 1549U;
    const std::uint32_t want_sse = 345U;
    const std::uint32_t want_str = ref_str_suite();
    const std::uint32_t want_dll_cdecl = (0x11223344U * 2654435761U) ^ (0x55667788U + 0x13579BDFU);
    const std::int32_t want_dll_stdcall = 17 * (-4) + 100;

    std::printf("differential parity:\n"
                "  int/switch:  got=0x%08x want=0x%08x\n"
                "  x87 FPU:     got=%u want=%u\n"
                "  SSE2:        got=%u want=%u\n"
                "  string ops:  got=%u want=%u\n"
                "  DLL cdecl:   got=0x%08x want=0x%08x\n"
                "  DLL stdcall: got=%d want=%d\n"
                "  edge cases:  got=0x%x want=0x7fff\n",
                got.int_result, want_int, got.x87_result, want_x87, got.sse_result, want_sse,
                got.str_result, want_str, got.dll_cdecl_result, want_dll_cdecl,
                got.dll_stdcall_result, want_dll_stdcall, got.edge_result);

    CHECK(got.int_result == want_int);
    CHECK(got.x87_result == want_x87);
    CHECK(got.sse_result == want_sse);
    CHECK(got.str_result == want_str);
    CHECK(got.dll_cdecl_result == want_dll_cdecl);
    CHECK(got.dll_stdcall_result == want_dll_stdcall);
    CHECK(got.edge_result == 0x7FFFU);

    if (g_failures != 0) {
        std::fprintf(stderr, "recomp32_llvm_test: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("recomp32_llvm_test: ALL PASSED (100%% parity across PE32 + multi-DLL rebase)\n");
    return 0;
#endif
}
