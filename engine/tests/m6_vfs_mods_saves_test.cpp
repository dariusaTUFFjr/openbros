// M6 unit tests: CachingVfs + non-destructive ModHideList (including Win32Shim FindFirstFileA /
// CreateFileA filtering), ModControlsDetector ZIP+MSU scanner, and how saves are written.

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "obs/platform/save_writes.h"
#include "obs/platform/saved_resolution.h"
#include "obs/platform/vfs.h"
#include "obs/recomp/coherent_coui_loader.h"
#include "obs/recomp/cpu_state.h"
#include "obs/recomp/guest_arena.h"
#include "obs/recomp/guest_heap.h"
#include "obs/recomp/runtime.h"
#include "obs/recomp/shim_win32.h"
#include "obs/recomp/teb32.h"

namespace {

int g_failures = 0;

void check(bool cond, const char* expr, int line) {
    if (!cond) {
        std::fprintf(stderr, "FAIL m6_vfs_mods_saves_test:%d: %s\n", line, expr);
        ++g_failures;
    }
}

#define CHECK(x) check(static_cast<bool>(x), #x, __LINE__)

// Builds a minimal valid uncompressed (method 0) ZIP archive with one entry.
std::vector<std::uint8_t> make_stored_zip(const std::string& entry_name,
                                          const std::string& content) {
    std::vector<std::uint8_t> z;
    auto put16 = [&](std::uint16_t v) {
        z.push_back(static_cast<std::uint8_t>(v & 0xFFU));
        z.push_back(static_cast<std::uint8_t>((v >> 8U) & 0xFFU));
    };
    auto put32 = [&](std::uint32_t v) {
        z.push_back(static_cast<std::uint8_t>(v & 0xFFU));
        z.push_back(static_cast<std::uint8_t>((v >> 8U) & 0xFFU));
        z.push_back(static_cast<std::uint8_t>((v >> 16U) & 0xFFU));
        z.push_back(static_cast<std::uint8_t>((v >> 24U) & 0xFFU));
    };

    // Local File Header
    put32(0x04034B50U);
    put16(20U);
    put16(0U);
    put16(0U);  // method 0 (stored)
    put16(0U);
    put16(0U);
    put32(0U);  // crc32 unused by scanner
    put32(static_cast<std::uint32_t>(content.size()));
    put32(static_cast<std::uint32_t>(content.size()));
    put16(static_cast<std::uint16_t>(entry_name.size()));
    put16(0U);
    z.insert(z.end(), entry_name.begin(), entry_name.end());
    z.insert(z.end(), content.begin(), content.end());

    const std::uint32_t cd_off = static_cast<std::uint32_t>(z.size());
    // Central Directory Header
    put32(0x02014B50U);
    put16(20U);
    put16(20U);
    put16(0U);
    put16(0U);
    put16(0U);
    put16(0U);
    put32(0U);
    put32(static_cast<std::uint32_t>(content.size()));
    put32(static_cast<std::uint32_t>(content.size()));
    put16(static_cast<std::uint16_t>(entry_name.size()));
    put16(0U);
    put16(0U);
    put16(0U);
    put16(0U);
    put32(0U);
    put32(0U);  // local header offset
    z.insert(z.end(), entry_name.begin(), entry_name.end());
    const std::uint32_t cd_size = static_cast<std::uint32_t>(z.size()) - cd_off;

    // EOCD
    put32(0x06054B50U);
    put16(0U);
    put16(0U);
    put16(1U);
    put16(1U);
    put32(cd_size);
    put32(cd_off);
    put16(0U);
    return z;
}

void test_win32_shim_non_destructive_mod_hiding(const std::filesystem::path& tmp_root) {
    const auto install_dir = tmp_root / "bb_install";
    const auto data_dir = install_dir / "data";
    const auto docs_dir = tmp_root / "bb_docs";
    std::filesystem::create_directories(data_dir);
    std::filesystem::create_directories(docs_dir);

    {
        std::ofstream(data_dir / "mod_msu.zip", std::ios::binary) << "msu";
        std::ofstream(data_dir / "mod_legends.zip", std::ios::binary) << "legends";
    }

    obs::recomp::GuestArena arena;
    CHECK(arena.init());
    obs::recomp::Runtime rt(arena);
    obs::recomp::GuestHeap heap(arena);
    obs::recomp::teb32::ProcessEnv32 proc(arena);
    obs::recomp::teb32::ThreadEnv32 tenv{};
    const auto sp_base = arena.alloc_region(0x10000U);
    CHECK(sp_base != 0U);
    CHECK(proc.create_thread(sp_base + 0xF000U, sp_base, tenv));

    obs::recomp::shim::Win32Config cfg;
    cfg.install_host_dir = install_dir.string();
    cfg.user_docs_host_dir = docs_dir.string();
    obs::recomp::shim::Win32Shim win32(rt, heap, proc, cfg);

    obs::platform::ModHideList hide;
    hide.set_hidden("data/mod_legends.zip", true);
    win32.mod_hide_list = &hide;

    CHECK(win32.bind(0x00600000U, "KERNEL32.dll", "FindFirstFileA"));
    CHECK(win32.bind(0x00600004U, "KERNEL32.dll", "FindNextFileA"));
    CHECK(win32.bind(0x00600008U, "KERNEL32.dll", "FindClose"));
    CHECK(win32.bind(0x0060000CU, "KERNEL32.dll", "CreateFileA"));
    CHECK(win32.bind(0x00600010U, "KERNEL32.dll", "GetFileAttributesA"));

    obs::recomp::CpuState cpu{};
    cpu.arena_base = arena.base_address();
    cpu.hooks = rt.hooks();
    cpu.teb = tenv.teb_va;
    cpu.gpr[4] = sp_base + 0x8000U;

    auto call_imp = [&](std::uint32_t slot, const std::vector<std::uint32_t>& args) -> std::uint32_t {
        for (auto it = args.rbegin(); it != args.rend(); ++it) {
            cpu.gpr[4] -= 4U;
            arena.write<std::uint32_t>(cpu.gpr[4], *it);
        }
        cpu.gpr[4] -= 4U;
        arena.write<std::uint32_t>(cpu.gpr[4], 0x00401234U);
        cpu.hooks->import_call(&cpu, slot);
        return cpu.gpr[0];
    };

    // FindFirstFileA("C:\\BattleBrothers\\data\\*.zip") must return only mod_msu.zip.
    const auto pat_va = heap.alloc_cstr("C:\\BattleBrothers\\data\\*.zip");
    const auto fd_va = heap.alloc(320U, true);
    const std::uint32_t fh = call_imp(0x00600000U, {pat_va, fd_va});
    CHECK(fh != 0xFFFFFFFFU);
    CHECK(arena.read_cstr(fd_va + 44U) == "mod_msu.zip");
    CHECK(call_imp(0x00600004U, {fh, fd_va}) == 0U);  // No second file — mod_legends.zip hidden!
    CHECK(call_imp(0x00600008U, {fh}) == 1U);

    // Direct CreateFileA & GetFileAttributesA on disabled mod must return not found,
    // while the real file remains untouched on disk.
    const auto hidden_va = heap.alloc_cstr("C:\\BattleBrothers\\data\\mod_legends.zip");
    CHECK(call_imp(0x00600010U, {hidden_va}) == 0xFFFFFFFFU);
    CHECK(call_imp(0x0060000CU, {hidden_va, 0x80000000U, 1U, 0U, 3U, 0x80U, 0U}) == 0xFFFFFFFFU);
    CHECK(std::filesystem::is_regular_file(data_dir / "mod_legends.zip"));

    // Two mods change the same file. The game takes the last one of the folder as Windows lists it, whatever
    // the case of the names, and the menus must come from the same mod.
    std::filesystem::remove(data_dir / "mod_msu.zip");
    for (const char* name : {"Mod_b.zip", "mod_a.zip"}) {
        const auto zip = make_stored_zip("ui/same.css", name);
        std::ofstream(data_dir / name, std::ios::binary).write(reinterpret_cast<const char*>(zip.data()),
                                                                static_cast<std::streamsize>(zip.size()));
    }
    const std::uint32_t both = call_imp(0x00600000U, {pat_va, fd_va});
    CHECK(both != 0xFFFFFFFFU && arena.read_cstr(fd_va + 44U) == "mod_a.zip");
    CHECK(call_imp(0x00600004U, {both, fd_va}) == 1U && arena.read_cstr(fd_va + 44U) == "Mod_b.zip");
    CHECK(call_imp(0x00600008U, {both}) == 1U);
    obs::recomp::CouiAssetArchive coui;
    std::vector<std::uint8_t> css;
    CHECK(coui.mount(install_dir, &hide) && coui.read_asset("coui://ui/same.css", css));
    CHECK(std::string(css.begin(), css.end()) == "Mod_b.zip");
    CHECK(obs::platform::windows_name_less("mod_z.zip", "mod__a.zip"));
}

std::string text_of(const std::filesystem::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), {});
}

// A save takes the place of the old one only when it is complete, and the old one becomes a backup.
void test_save_writes(const std::filesystem::path& tmp_root) {
    const auto dir = tmp_root / "saves";
    std::filesystem::create_directories(dir);
    const auto save = dir / "Ironman.SAV";
    const auto bak = [&](int i) { return text_of(obs::platform::SaveWrites::backup_path(save, i)); };
    obs::platform::SaveWrites saves;
    std::vector<std::string> lost;
    saves.on_failed = [&](const std::string& name) { lost.push_back(name); };
    const auto write = [&](const std::string& what, bool finished = true) {
        std::FILE* const f = saves.open(save.string(), "wb");
        CHECK(f != nullptr);
        if (f == nullptr) return false;
        CHECK(std::fwrite(what.data(), 1U, what.size(), f) == what.size());
        CHECK(saves.busy());
        return saves.close(f, finished);
    };

    for (const char* const day : {"day 1", "day 2", "day 3", "day 4", "day 5"}) CHECK(write(day));
    CHECK(!saves.busy());
    CHECK(text_of(save) == "day 5" && bak(1) == "day 4" && bak(2) == "day 3" && bak(3) == "day 2");

    // While it is written, the old one is untouched. A game that ends in the middle changes nothing.
    std::FILE* const f = saves.open(save.string(), "wb");
    CHECK(f != nullptr && std::fputs("day", f) >= 0 && std::fflush(f) == 0);
    CHECK(text_of(save) == "day 5");
    CHECK(saves.open(save.string(), "wb") == nullptr);  // nobody else meanwhile
    CHECK(!saves.close(f, false));
    CHECK(text_of(save) == "day 5" && bak(1) == "day 4" && lost.empty());

    // The same after a write that did not go through, and the player hears of it.
    std::FILE* const g = saves.open(save.string(), "wb");
    CHECK(g != nullptr);
    saves.failed(g);
    CHECK(!saves.close(g));
    CHECK(text_of(save) == "day 5" && bak(1) == "day 4" && lost == std::vector<std::string>{"Ironman.SAV"});

    // Without room for another file: `/dev/full` takes the place of the disk.
#ifndef _WIN32
    std::filesystem::create_symlink("/dev/full", save.string() + obs::platform::SaveWrites::kUnfinished);
    std::FILE* const h = saves.open(save.string(), "wb");
    CHECK(h != nullptr && std::fputs("day 6", h) >= 0);
    CHECK(h != nullptr && !saves.close(h));
    CHECK(text_of(save) == "day 5" && lost.size() == 2U);
#endif

    // A gap in the backups is filled before anything older is given up.
    std::filesystem::remove(obs::platform::SaveWrites::backup_path(save, 2));
    CHECK(write("day 6"));
    CHECK(text_of(save) == "day 6" && bak(1) == "day 5" && bak(2) == "day 4" && bak(3) == "day 2");

    // Changing a part of a save works on a copy.
    std::FILE* const p = saves.open(save.string(), "r+b");
    CHECK(p != nullptr && std::fputs("DAY", p) >= 0 && text_of(save) == "day 6");
    CHECK(p != nullptr && saves.close(p));
    CHECK(text_of(save) == "DAY 6" && bak(1) == "day 6");
    CHECK(saves.open((dir / "none.sav").string(), "r+b") == nullptr);

    // A save that the game deletes, such as a lost Ironman campaign's, stays as a backup. Other files do not.
    saves.keep_before_delete(save.string());
    std::filesystem::remove(save);
    CHECK(bak(1) == "DAY 6" && bak(2) == "day 6");
    { std::ofstream(dir / "note.txt") << "x"; }
    saves.keep_before_delete((dir / "note.txt").string());
    CHECK(!std::filesystem::exists(dir / "note.txt.bak1"));
    CHECK(write("DAY 6"));

    saves.keep_backups = false;
    CHECK(write("day 7"));
    CHECK(text_of(save) == "day 7" && bak(1) == "DAY 6");

    // Other files are written as they are.
    std::FILE* const log = saves.open((dir / "log.html").string(), "wb");
    CHECK(log != nullptr && !saves.busy() && std::fputs("x", log) >= 0 && saves.close(log));
    CHECK(text_of(dir / "log.html") == "x");

    std::ofstream(dir / "killed.sav.obs_tmp") << "half";
    obs::platform::SaveWrites::remove_unfinished(tmp_root);
    CHECK(!std::filesystem::exists(dir / "killed.sav.obs_tmp") && text_of(save) == "day 7");
    // Whatever the case of the name.
    std::ofstream(dir / "Killed.SAV.obs_tmp") << "half";
    obs::platform::SaveWrites::remove_unfinished(tmp_root);
    CHECK(!std::filesystem::exists(dir / "Killed.SAV.obs_tmp"));
    CHECK(obs::platform::SaveWrites::is_own_file("Ironman.SAV.bak1"));

    // A backup that cannot move on (here a folder is in its way) stays, and so does the one before it.
    saves.keep_backups = true;
    std::filesystem::remove(obs::platform::SaveWrites::backup_path(save, 3));
    std::filesystem::create_directories(obs::platform::SaveWrites::backup_path(save, 3) / "in the way");
    const std::string first = bak(1);
    const std::string second = bak(2);
    CHECK(!first.empty() && write("day 8") && text_of(save) == "day 8" && bak(1) == first && bak(2) == second);

    // Whoever hears of a failure may look at the saves.
    bool asked = false;
    saves.on_failed = [&](const std::string&) { asked = !saves.busy(); };
    std::FILE* const last = saves.open(save.string(), "wb");
    saves.failed(last);
    CHECK(!saves.close(last) && asked);
    CHECK(obs::platform::SaveWrites::is_own_file("a.sav.bak2") && !obs::platform::SaveWrites::is_own_file("a.sav"));
}

}  // namespace

// The size in the game's settings file follows the size the app gives the game; anything else stays.
void test_saved_resolution(const std::filesystem::path& tmp_root) {
    const auto path = tmp_root / "config.cfg";
    std::string file(209U, '\x7F');
    const auto put = [&file](std::size_t at, std::uint32_t v) { std::memcpy(file.data() + at, &v, sizeof(v)); };
    const auto write = [&] { std::ofstream(path, std::ios::binary) << file; };
    const auto read = [&path] {
        std::ifstream f(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(f), {});
    };
    CHECK(!obs::platform::update_saved_resolution(path, 2090U, 936U));  // no file: none is made
    CHECK(!std::filesystem::exists(path));
    put(10U, 2412U);
    put(14U, 1080U);
    put(18U, 32U);
    write();
    CHECK(obs::platform::update_saved_resolution(path, 2090U, 936U));
    put(10U, 2090U);
    put(14U, 936U);
    CHECK(read() == file);
    CHECK(!obs::platform::update_saved_resolution(path, 2090U, 936U));  // already so
    put(18U, 7U);                                                       // not the layout we know
    write();
    CHECK(!obs::platform::update_saved_resolution(path, 2412U, 1080U));
    CHECK(read() == file);
}

int main() {
    const auto tmp = std::filesystem::temp_directory_path() / "openbros_m6_test";
    std::error_code ec;
    std::filesystem::remove_all(tmp, ec);
    std::filesystem::create_directories(tmp, ec);

    test_win32_shim_non_destructive_mod_hiding(tmp);
    test_save_writes(tmp);
    test_saved_resolution(tmp);

    std::filesystem::remove_all(tmp, ec);
    if (g_failures != 0) {
        std::fprintf(stderr, "m6_vfs_mods_saves_test: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("m6_vfs_mods_saves_test: ALL PASSED\n");
    return 0;
}
