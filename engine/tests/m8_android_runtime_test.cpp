// M8 Android Runtime, `CouiAssetArchive` (STORED + DEFLATE), Bidirectional Coherent JS <-> C++
// `ArgumentsBinder` / `Binder::Read` (+0x44), and `GuestSession` Test Suite.

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

#include "obs/audio/stereo_mixer.h"
#include "obs/graphics/gles32_backend.h"
#include "obs/platform/vfs.h"
#include "obs/recomp/coherent_coui_loader.h"
#include "obs/recomp/cpu_state.h"
#include "obs/recomp/guest_arena.h"
#include "obs/recomp/guest_heap.h"
#include "obs/recomp/guest_session.h"
#include "obs/recomp/input_hub.h"
#include "obs/recomp/runtime.h"
#include "obs/recomp/shim_coherent_uigt.h"
#include "obs/recomp/teb32.h"
#include "synthetic_pe32.h"

#if defined(OBS_HAS_ZLIB)
#include <zlib.h>
#endif

namespace {

int g_failures = 0;

#define CHECK(cond)                                                                         \
    do {                                                                                    \
        if (!(cond)) {                                                                      \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);            \
            ++g_failures;                                                                   \
        }                                                                                   \
    } while (0)

// Minimal single-entry ZIP writer supporting both STORED (method 0) and DEFLATE (method 8).
std::vector<std::uint8_t> make_zip(const std::string& entry_name,
                                   const std::string& payload,
                                   bool deflate) {
    std::vector<std::uint8_t> comp(payload.begin(), payload.end());
    std::uint16_t method = 0U;
#if defined(OBS_HAS_ZLIB)
    if (deflate) {
        method = 8U;
        std::vector<std::uint8_t> zbuf(payload.size() + 64U);
        z_stream zs{};
        deflateInit2(&zs, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY);
        zs.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(payload.data()));
        zs.avail_in = static_cast<uInt>(payload.size());
        zs.next_out = zbuf.data();
        zs.avail_out = static_cast<uInt>(zbuf.size());
        ::deflate(&zs, Z_FINISH);
        zbuf.resize(static_cast<std::size_t>(zs.total_out));
        deflateEnd(&zs);
        comp = std::move(zbuf);
    }
#else
    (void)deflate;
#endif

    std::vector<std::uint8_t> out;
    auto u16 = [&](std::uint16_t v) {
        out.push_back(static_cast<std::uint8_t>(v & 0xFFU));
        out.push_back(static_cast<std::uint8_t>((v >> 8U) & 0xFFU));
    };
    auto u32 = [&](std::uint32_t v) {
        u16(static_cast<std::uint16_t>(v & 0xFFFFU));
        u16(static_cast<std::uint16_t>((v >> 16U) & 0xFFFFU));
    };

    const std::uint32_t comp_sz = static_cast<std::uint32_t>(comp.size());
    const std::uint32_t uncomp_sz = static_cast<std::uint32_t>(payload.size());
    const std::uint16_t nlen = static_cast<std::uint16_t>(entry_name.size());

    // Local file header
    u32(0x04034B50U);
    u16(20U);
    u16(0U);
    u16(method);
    u16(0U);
    u16(0U);
    u32(0U);
    u32(comp_sz);
    u32(uncomp_sz);
    u16(nlen);
    u16(0U);
    out.insert(out.end(), entry_name.begin(), entry_name.end());
    out.insert(out.end(), comp.begin(), comp.end());

    // Central directory header
    const std::uint32_t cd_off = static_cast<std::uint32_t>(out.size());
    u32(0x02014B50U);
    u16(20U);
    u16(20U);
    u16(0U);
    u16(method);
    u16(0U);
    u16(0U);
    u32(0U);
    u32(comp_sz);
    u32(uncomp_sz);
    u16(nlen);
    u16(0U);
    u16(0U);
    u16(0U);
    u16(0U);
    u32(0U);
    u32(0U);
    out.insert(out.end(), entry_name.begin(), entry_name.end());
    const std::uint32_t cd_sz = static_cast<std::uint32_t>(out.size()) - cd_off;

    // EOCD
    u32(0x06054B50U);
    u16(0U);
    u16(0U);
    u16(1U);
    u16(1U);
    u32(cd_sz);
    u32(cd_off);
    u16(0U);
    return out;
}

void write_bytes(const std::filesystem::path& p, const std::vector<std::uint8_t>& data) {
    std::filesystem::create_directories(p.parent_path());
    std::ofstream f(p, std::ios::binary);
    f.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
}

void test_coui_asset_archive() {
    const auto root = std::filesystem::temp_directory_path() / "openbros_m8_coui_test";
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    std::filesystem::create_directories(root / "data", ec);

    // Base game `data_001.dat` (DEFLATE when zlib enabled) + community mod `mod_ui_tweak.zip` (STORED).
    write_bytes(root / "data" / "data_001.dat",
                make_zip("ui/main.html", "<html><body>Base Battle Brothers UI</body></html>", true));
    write_bytes(root / "data" / "mod_ui_tweak.zip",
                make_zip("ui/main.html", "<html><body>Modded Battle Brothers UI</body></html>", false));

    // 1. With mod enabled: mod wins over `data_001.dat`.
    obs::platform::ModHideList hide;
    obs::recomp::CouiAssetArchive arc;
    CHECK(arc.mount(root, &hide));
    CHECK(arc.archive_count() == 2U);

    std::vector<std::uint8_t> out;
    CHECK(arc.read_asset("coui://ui/main.html?v=2", out));
    CHECK(std::string(out.begin(), out.end()) == "<html><body>Modded Battle Brothers UI</body></html>");

    // 2. Path traversal must be rejected.
    CHECK(!arc.read_asset("../secret.txt", out));

    // 3. With `mod_ui_tweak.zip` hidden via `ModHideList`: falls back cleanly to `data_001.dat` (DEFLATE!).
    hide.set_hidden("data/mod_ui_tweak.zip", true);
    CHECK(arc.mount(root, &hide));
    CHECK(arc.archive_count() == 1U);
    CHECK(arc.read_asset("ui\\MAIN.HTML", out));
    CHECK(std::string(out.begin(), out.end()) == "<html><body>Base Battle Brothers UI</body></html>");

    // 4. Loose file override under `data/` takes top priority.
    const std::string loose = "<html><body>Loose Override</body></html>";
    write_bytes(root / "data" / "ui" / "main.html",
                std::vector<std::uint8_t>(loose.begin(), loose.end()));
    CHECK(arc.read_asset("coui://ui/main.html", out));
    CHECK(std::string(out.begin(), out.end()) == loose);

    std::filesystem::remove_all(root, ec);
}

void test_coui_file_names() {
    const auto root = std::filesystem::temp_directory_path() / "openbros_m8_names_test";
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    std::string wave;
    for (int i = 0; i < 20000; ++i) wave += std::to_string(i * 7919);
    write_bytes(root / "data" / "data_001.dat", make_zip("sounds/long.wav", wave, true));
    write_bytes(root / "data" / "data_002.dat", make_zip("ui/empty.css", "", true));
    write_bytes(root / "data" / "data_003.dat", make_zip("gfx/a..b.png", "dots", false));
    std::filesystem::create_directories(root / "data" / "UI" / "Mods");
    std::ofstream(root / "data" / "UI" / "Mods" / "Style.CSS") << "loose";
    std::ofstream(root / "secret.txt") << "no";
    obs::platform::ModHideList hide;
    obs::recomp::CouiAssetArchive archive;
    CHECK(archive.mount(root.string(), &hide));
    std::vector<std::uint8_t> out;
    const auto text = [&] { return std::string(out.begin(), out.end()); };

    CHECK(archive.read_asset("coui://ui/mods/style.css", out) && text() == "loose");
    CHECK(archive.read_asset("gfx/a..b.png", out) && text() == "dots");  // two dots in a name lead nowhere
    CHECK(!archive.read_asset("../secret.txt", out) && !archive.read_asset("ui/../../secret.txt", out));
    CHECK(!archive.read_asset("ui/..", out));
#if defined(OBS_HAS_ZLIB)
    CHECK(archive.read_asset("ui/empty.css", out) && out.empty());
    CHECK(archive.read_start("sounds/long.wav", 100U, out) == wave.size() && text() == wave.substr(0U, 100U));
    CHECK(archive.read_start("sounds/long.wav", 1U << 20U, out) == wave.size() && text() == wave);
#endif
    CHECK(archive.read_end("gfx/a..b.png", 2U, out) == 4U && text() == "ts");
    CHECK(archive.read_end("gfx/a..b.png", 9U, out) == 4U && text() == "dots");
    CHECK(archive.read_end("sounds/long.wav", 100U, out) == 0U);  // compressed
    CHECK(archive.read_start("sounds/none.wav", 100U, out) == 0U);
    CHECK(archive.read_start("ui/mods/style.css", 100U, out) == 0U);
    std::filesystem::remove_all(root, ec);
}

void test_coherent_bidirectional_js_call_marshaling() {
    // 1. Verify JSON array argument parser.
    const auto args = obs::recomp::shim::CoherentUigtShim::parse_json_args(
        "[\"MainMenuScreen\", \"main_menu.html\", 42, true, null, {\"k\":1}]");
    CHECK(args.size() == 6U);
    CHECK(args[0].str == "MainMenuScreen");
    CHECK(args[1].str == "main_menu.html");
    CHECK(args[2].num == 42.0);
    CHECK(args[3].boolean == true);
    CHECK(args[4].type == obs::recomp::shim::CoherentUigtShim::JsonValue::Type::null_v);
    CHECK(args[5].keys == std::vector<std::string>{"k"} && args[5].items.size() == 1U && args[5].items[0].num == 1.0);
    const auto odd = obs::recomp::shim::CoherentUigtShim::parse_json_args("[\"\\u00e9\\ud83d\\ude00\\\"\",[[],{}],{\"a\"");
    CHECK(odd.size() == 3U && odd[0].str == "\xC3\xA9\xF0\x9F\x98\x80\"" && odd[1].items.size() == 2U);

    // 2. Verify guest `ArgumentsBinder` (+0x04/+0x08/+0x0C/+0x10/+0x14) + `Binder::Read` (+0x44)
    //    inside a live `UISystem::Advance()` (+0x18) drain!
    obs::recomp::GuestArena arena;
    CHECK(arena.init());
    obs::recomp::GuestHeap heap(arena);
    obs::recomp::Runtime rt(arena);
    obs::recomp::teb32::ProcessEnv32 proc(arena);
    obs::recomp::teb32::ThreadEnv32 thread{};
    CHECK(proc.create_thread(0x20000000U, 0x1FFF0000U, thread));

    obs::recomp::shim::CoherentUigtShim coherent(rt, heap);
    int resolved_id = -1;
    std::string resolved_json;
    coherent.on_resolve_call = [&](int id, const std::string& json) {
        resolved_id = id;
        resolved_json = json;
    };

    // Fake guest `IEventHandler::Invoke(ArgumentsBinder* ab)` translated function!
    static obs::recomp::GuestArena* g_arena = nullptr;
    static obs::recomp::Runtime* g_rt = nullptr;
    static obs::recomp::GuestHeap* g_heap = nullptr;
    static std::string g_arg0;
    static std::string g_arg1;
    static std::uint32_t g_has_err = 99U;
    g_arena = &arena;
    g_rt = &rt;
    g_heap = &heap;
    g_arg0.clear();
    g_arg1.clear();
    g_has_err = 99U;

    auto fake_invoke_fn = +[](obs::recomp::CpuState* s) {
        const std::uint32_t ab_va = g_rt->stack_arg32(*s, 0U);
        const std::uint32_t ab_vtbl = g_arena->read<std::uint32_t>(ab_va);

        auto call_vt = [&](std::uint32_t obj, std::uint32_t off, std::initializer_list<std::uint32_t> a) {
            const std::uint32_t vt = g_arena->read<std::uint32_t>(obj);
            const std::uint32_t fn = g_arena->read<std::uint32_t>(vt + off);
            for (auto it = a.end(); it != a.begin();) {
                --it;
                s->gpr[4] -= 4U;
                g_arena->write<std::uint32_t>(s->gpr[4], *it);
            }
            s->gpr[4] -= 4U;
            g_arena->write<std::uint32_t>(s->gpr[4], 0x0040DEADU);
            s->gpr[1] = obj;
            g_rt->hooks()->dispatch(s, fn);
            return s->gpr[0];
        };

        const std::uint32_t p_ptr = g_heap->alloc(8U, true);
        const std::uint32_t p_len = p_ptr + 4U;

        // Read arg 0 (`MainMenuScreen`) via ArgumentsBinder+0x04 -> Binder+0x44
        const std::uint32_t b0 = call_vt(ab_va, 0x04U, {0U});
        call_vt(b0, 0x44U, {p_ptr, p_len});
        g_arg0 = g_arena->read_cstr(g_arena->read<std::uint32_t>(p_ptr));

        // Read arg 1 (`main_menu_screen.html`) via ArgumentsBinder+0x04 -> Binder+0x44
        const std::uint32_t b1 = call_vt(ab_va, 0x04U, {1U});
        call_vt(b1, 0x44U, {p_ptr, p_len});
        g_arg1 = g_arena->read_cstr(g_arena->read<std::uint32_t>(p_ptr));

        // Check HasError (+0x14)
        g_has_err = call_vt(ab_va, 0x14U, {});

        // Write return value via ResultBegin (+0x08) -> Binder::Bind(const char*) (+0x14) -> ResultEnd (+0x0C)
        const std::uint32_t res_b = call_vt(ab_va, 0x08U, {});
        call_vt(res_b, 0x14U, {g_heap->alloc_cstr("registered_ok")});
        (void)ab_vtbl;
        call_vt(ab_va, 0x0CU, {});

        g_rt->return_from_import(*s, 4U);  // thiscall 1 arg
    };

    constexpr std::uint32_t kFakeInvokeVa = 0x0056E8C0U;
    const obs::recomp::FnRow row{kFakeInvokeVa, 0U, fake_invoke_fn};
    rt.add_table(&row, 1U);

    // Create UISystem -> View -> BindCall("registerScreen", fake_handler)
    const std::uint32_t iat = arena.alloc_region(0x1000U);
    CHECK(coherent.bind_iat(iat, "InitializeUIGTSystem"));

    obs::recomp::CpuState cpu{};
    cpu.arena_base = arena.base_address();
    cpu.hooks = rt.hooks();
    cpu.teb = thread.teb_va;
    cpu.gpr[4] = arena.alloc_region(0x10000U) + 0x8000U;

    cpu.gpr[4] -= 4U; arena.write<std::uint32_t>(cpu.gpr[4], 0x0040DEADU);
    rt.hooks()->import_call(&cpu, iat);
    const std::uint32_t sys_va = cpu.gpr[0];
    CHECK(sys_va != 0U);

    // CreateView(+0x04)
    const std::uint32_t sys_vtbl = arena.read<std::uint32_t>(sys_va);
    const std::uint32_t create_view_fn = arena.read<std::uint32_t>(sys_vtbl + 0x04U);
    for (std::uint32_t a : {0U, heap.alloc_cstr("coui://ui/main.html"), 0U}) {
        cpu.gpr[4] -= 4U; arena.write<std::uint32_t>(cpu.gpr[4], a);
    }
    cpu.gpr[4] -= 4U; arena.write<std::uint32_t>(cpu.gpr[4], 0x0040DEADU);
    cpu.gpr[1] = sys_va;
    rt.hooks()->dispatch(&cpu, create_view_fn);
    const std::uint32_t view_va = cpu.gpr[0];
    CHECK(view_va != 0U);

    // Allocate guest IEventHandler object pointing to vtable with +0x04 = kFakeInvokeVa
    const std::uint32_t h_vtbl = heap.alloc(16U, true);
    arena.write<std::uint32_t>(h_vtbl + 0x04U, kFakeInvokeVa);
    const std::uint32_t h_obj = heap.alloc(16U, true);
    arena.write<std::uint32_t>(h_obj, h_vtbl);

    // View::BindCall(+0xBC)
    const std::uint32_t view_vtbl = arena.read<std::uint32_t>(view_va);
    const std::uint32_t bind_call_fn = arena.read<std::uint32_t>(view_vtbl + 0xBCU);
    cpu.gpr[4] -= 4U; arena.write<std::uint32_t>(cpu.gpr[4], h_obj);
    cpu.gpr[4] -= 4U; arena.write<std::uint32_t>(cpu.gpr[4], heap.alloc_cstr("registerScreen"));
    cpu.gpr[4] -= 4U; arena.write<std::uint32_t>(cpu.gpr[4], 0x0040DEADU);
    cpu.gpr[1] = view_va;
    rt.hooks()->dispatch(&cpu, bind_call_fn);

    // Enqueue JS call from WebView thread, then tick UISystem::Advance (+0x18)!
    coherent.enqueue_js_call(7, "registerScreen", "[\"MainMenuScreen\",\"main_menu_screen.html\"]");
    const std::uint32_t adv_fn = arena.read<std::uint32_t>(sys_vtbl + 0x18U);
    cpu.gpr[4] -= 4U; arena.write<std::uint32_t>(cpu.gpr[4], 0x0040DEADU);
    cpu.gpr[1] = sys_va;
    rt.hooks()->dispatch(&cpu, adv_fn);

    CHECK(g_arg0 == "MainMenuScreen");
    CHECK(g_arg1 == "main_menu_screen.html");
    CHECK(g_has_err == 0U);
    CHECK(resolved_id == 7);
    CHECK(resolved_json == "\"registered_ok\"");

    // 3. `callSQ(screen, function, value)` as the game reads it (0x56ac10, 0x56a7f0): count, int,
    //    string, then a value of any type, nested ones included. The result is what was read.
    static const auto call = [](obs::recomp::CpuState* s, std::uint32_t obj, std::uint32_t off,
                                std::initializer_list<std::uint32_t> a) {
        const std::uint32_t sp = s->gpr[4];
        for (auto it = a.end(); it != a.begin();) {
            s->gpr[4] -= 4U;
            g_arena->write<std::uint32_t>(s->gpr[4], *--it);
        }
        s->gpr[4] -= 4U;
        g_arena->write<std::uint32_t>(s->gpr[4], 0x0040DEADU);
        s->gpr[1] = obj;
        g_rt->hooks()->dispatch(s, g_arena->read<std::uint32_t>(g_arena->read<std::uint32_t>(obj) + off));
        CHECK(s->gpr[4] == sp);
        return s->gpr[0];
    };
    static std::string g_read;
    static const auto read_text = [](obs::recomp::CpuState* s, std::uint32_t b) {
        const std::uint32_t out = g_heap->alloc(8U, true);
        call(s, b, 0x44U, {out, out + 4U});
        const std::string text = g_arena->read_cstr(g_arena->read<std::uint32_t>(out));
        CHECK(g_arena->read<std::uint32_t>(out + 4U) == text.size());
        return text;
    };
    static void (*read_any)(obs::recomp::CpuState*, std::uint32_t) = nullptr;
    read_any = [](obs::recomp::CpuState* s, std::uint32_t b) {
        const std::uint32_t out = g_heap->alloc(8U, true);
        switch (call(s, b, 0xDCU, {})) {
            case 0U: call(s, b, 0xBCU, {}); g_read += "null"; break;
            case 1U: call(s, b, 0x70U, {out}); g_read += g_arena->read<std::uint8_t>(out) != 0U ? "yes" : "no"; break;
            case 2U: call(s, b, 0x48U, {out}); g_read += std::to_string(static_cast<int>(g_arena->read<double>(out))); break;
            case 3U: g_read += "'" + read_text(s, b) + "'"; break;
            case 4U: {
                const std::uint32_t n = call(s, b, 0xD0U, {});
                g_read += "{";
                for (std::uint32_t i = 0; i < n; ++i) {
                    call(s, b, 0xD4U, {});
                    g_read += read_text(s, b) + "=";
                    read_any(s, b);
                    g_read += ";";
                }
                call(s, b, 0xD8U, {});
                g_read += "}";
                break;
            }
            case 5U: {
                const std::uint32_t n = call(s, b, 0xC4U, {});
                g_read += "[";
                for (std::uint32_t i = 0; i < n; ++i) {
                    call(s, b, 0xC8U, {i});
                    read_any(s, b);
                    g_read += ";";
                }
                call(s, b, 0xCCU, {});
                g_read += "]";
                break;
            }
            default: g_read += "?"; break;
        }
    };
    constexpr std::uint32_t kCallSqVa = 0x0056AC10U;
    const obs::recomp::FnRow call_sq{kCallSqVa, 0U, +[](obs::recomp::CpuState* s) {
        const std::uint32_t ab = g_rt->stack_arg32(*s, 0U);
        const std::uint32_t result = call(s, ab, 0x08U, {});
        CHECK(result != 0U);
        const std::uint32_t count = call(s, result, 0xE0U, {});
        const std::uint32_t out = g_heap->alloc(8U, true);
        call(s, call(s, ab, 0x04U, {0U}), 0x6CU, {out});
        g_read = std::to_string(count) + ":" + std::to_string(g_arena->read<std::int32_t>(out)) + ":";
        g_read += read_text(s, call(s, ab, 0x04U, {1U})) + ":";
        read_any(s, call(s, ab, 0x04U, {2U}));
        call(s, call(s, ab, 0x08U, {}), 0x3CU, {5U});
        call(s, ab, 0x0CU, {});
        call(s, ab, 0x0CU, {});
        g_rt->return_from_import(*s, 4U);
    }};
    rt.add_table(&call_sq, 1U);
    arena.write<std::uint32_t>(h_vtbl + 0x04U, kCallSqVa);
    coherent.enqueue_js_call(8, "registerScreen",
        "[-3,\"onQuery\",{\"a\":[1,{\"b\":\"x\"},[]],\"c\":true,\"d\":null,\"e\":{}}]");
    cpu.gpr[4] -= 4U; arena.write<std::uint32_t>(cpu.gpr[4], 0x0040DEADU);
    cpu.gpr[1] = sys_va;
    rt.hooks()->dispatch(&cpu, adv_fn);
    CHECK(g_read == "3:-3:onQuery:{a=[1;{b='x';};[];];c=yes;d=null;e={};}");
    CHECK(resolved_id == 8 && resolved_json == "5");

    // Every method removes its arguments: View KeyEvent/MouseEvent (each input event of the game) and
    // UISystem +0x14.
    for (const auto& [obj, off] : {std::pair{view_va, 0x1CU}, std::pair{view_va, 0x20U}, std::pair{sys_va, 0x14U}}) {
        const std::uint32_t esp = cpu.gpr[4];
        (void)call(&cpu, obj, off, {1U});
        CHECK(cpu.gpr[4] == esp);
        cpu.gpr[4] = esp;
    }

    // A picture drawn by the game: `ResourceHandler::OnResourceRequest`, called as at 0x54c640.
    constexpr std::uint32_t kResourceVa = 0x0054C370U;
    const obs::recomp::FnRow on_request{kResourceVa, 0U, +[](obs::recomp::CpuState* s) {
        const std::uint32_t request = g_rt->stack_arg32(*s, 0U);
        const std::uint32_t response = g_rt->stack_arg32(*s, 1U);
        const std::uint32_t esp = s->gpr[4];
        const std::string url = g_arena->read_cstr(call(s, request, 0x00U, {}));
        if (url == "coui://procedural/tacticalentity(7)") {
            call(s, response, 0x04U, {200U});
            call(s, response, 0x08U, {4U, 0U});
            call(s, response, 0x10U, {g_heap->alloc_cstr("image/png")});
            call(s, response, 0x14U, {g_heap->alloc_cstr("PNG!"), 4U, 0U});
            call(s, response, 0x1CU, {});
        } else {
            call(s, response, 0x20U, {});
        }
        call(s, response, 0x24U, {});
        CHECK(s->gpr[4] == esp);
        g_rt->return_from_import(*s, 8U);
    }};
    rt.add_table(&on_request, 1U);
    const std::uint32_t r_vtbl = heap.alloc(16U, true);
    arena.write<std::uint32_t>(r_vtbl + 0x04U, kResourceVa);
    const std::uint32_t r_obj = heap.alloc(16U, true);
    arena.write<std::uint32_t>(r_obj, r_vtbl);
    const std::uint32_t info = heap.alloc(32U, true);
    arena.write<std::uint32_t>(info + 0x0CU, r_obj);
    for (std::uint32_t a : {0U, heap.alloc_cstr("coui://ui/main.html"), info}) {
        cpu.gpr[4] -= 4U; arena.write<std::uint32_t>(cpu.gpr[4], a);
    }
    cpu.gpr[4] -= 4U; arena.write<std::uint32_t>(cpu.gpr[4], 0x0040DEADU);
    cpu.gpr[1] = sys_va;
    rt.hooks()->dispatch(&cpu, create_view_fn);
    const auto good = coherent.request_resource("coui://procedural/tacticalentity(7)");
    const auto bad = coherent.request_resource("coui://procedural/other");
    cpu.gpr[4] -= 4U; arena.write<std::uint32_t>(cpu.gpr[4], 0x0040DEADU);
    cpu.gpr[1] = sys_va;
    rt.hooks()->dispatch(&cpu, adv_fn);
    std::vector<std::uint8_t> picture;
    CHECK(good->wait(std::chrono::milliseconds(0), picture));
    CHECK(std::string(picture.begin(), picture.end()) == "PNG!");
    CHECK(!bad->wait(std::chrono::milliseconds(0), picture));
}

void test_drawn_cursor_is_hidden() {
    obs::recomp::GuestArena arena;
    CHECK(arena.init());
    obs::recomp::GuestSession::hide_drawn_cursor(arena);  // no game image: must not touch memory
    CHECK(arena.commit_range(0x00666000U, 0x1000U));
    obs::recomp::GuestSession::hide_drawn_cursor(arena);  // no UI yet
    const std::uint32_t block = arena.alloc_region(0x1000U);
    arena.write<std::uint32_t>(0x00666A40U, block);
    arena.write<std::uint32_t>(block + 0x0CU, block + 0x100U);
    arena.write<std::uint32_t>(block + 0x108U, block + 0x200U);
    obs::recomp::GuestSession::hide_drawn_cursor(arena);  // not a `UICursor`
    CHECK(arena.read<std::uint8_t>(block + 0x218U) == 0U);
    for (const std::uint32_t vtable : {0x0062A400U, 0x0062A3E8U}) {  // GOG 1.5.1.8, 1.5.2.3
        arena.write<std::uint32_t>(block + 0x200U, vtable);
        arena.write<std::uint8_t>(block + 0x218U, 0U);
        obs::recomp::GuestSession::hide_drawn_cursor(arena);
        CHECK(arena.read<std::uint8_t>(block + 0x218U) == 1U);
    }
    obs::recomp::GuestSession::set_pointer_over_menu(arena, true);
    CHECK(arena.read<std::uint8_t>(block + 0x138U) == 1U);
    obs::recomp::GuestSession::set_pointer_over_menu(arena, false);
    CHECK(arena.read<std::uint8_t>(block + 0x138U) == 0U);
    obs::recomp::GuestSession::put_pointer(arena, 5, 7);  // no input yet: nothing happens
    arena.write<std::uint32_t>(0x00666A58U, block + 0x300U);
    obs::recomp::GuestSession::put_pointer(arena, 1234, 567);
    CHECK(arena.read<std::int32_t>(block + 0x324U) == 1234 && arena.read<std::int32_t>(block + 0x328U) == 567);
}

void test_guest_session_clean_validation() {
    obs::graphics::Gles32Backend gles;
    obs::recomp::shim::InputHub input;
    obs::audio::StereoMixer mixer;
    obs::platform::ModHideList hide;
    obs::recomp::GuestSession sess;
    obs::recomp::GuestSessionConfig cfg{};
    cfg.install_dir = (std::filesystem::temp_directory_path() / "openbros_missing_dir").string();
    std::string err;
    CHECK(!sess.prepare(cfg, gles, input, mixer, hide, {}, &err));
    CHECK(err.find("Missing PE32 binary") != std::string::npos);
}

// The whole start with a made-up game and stand-ins for its translated code.
void test_guest_session_start() {
    using obs::recomp::Notice;
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "openbros_m8_session_test";
    std::error_code ec;
    fs::remove_all(root, ec);
    const std::vector<std::uint8_t> program = obs::test::make_synthetic_pe32(false, false);
    for (const char* name : {"BattleBrothers.exe", "msvcp140.dll", "vcruntime140.dll"}) {
        write_bytes(root / "win32" / name, program);
    }
    const std::uint64_t hash = obs::recomp::content_hash64(program.data(), program.size());
    const fs::path cache = root / "cache";
    const auto add_part = [&](const std::string& image, std::uint32_t base, std::uint64_t image_hash, int index,
                              int count, std::uint32_t abi = obs::recomp::kTranslationAbi) {
        fs::create_directories(cache, ec);
        const fs::path so = cache / ("batch_" + image + "_O1_" + std::to_string(index) + ".so");
        fs::copy_file(OPENBROS_FAKE_BATCH, so, fs::copy_options::overwrite_existing, ec);
        std::ofstream(so.string() + ".txt") << abi << ' ' << base << ' ' << image_hash << ' ' << index << ' ' << count;
    };
    const auto start = [&](std::vector<Notice>* notices = nullptr) {
        obs::graphics::Gles32Backend gles;
        obs::recomp::shim::InputHub input;
        obs::audio::StereoMixer mixer;
        obs::platform::ModHideList hide;
        obs::recomp::GuestSession session;
        obs::recomp::GuestSessionConfig cfg{};
        cfg.install_dir = root.string();
        cfg.user_docs_dir = (root / "user").string();
        cfg.recomp_cache_dir = cache.string();
        obs::recomp::GuestSessionCallbacks callbacks{};
        if (notices != nullptr) {
            callbacks.on_notice = [notices](Notice n, const std::string&) { notices->push_back(n); };
        }
        std::string error;
        return session.prepare(cfg, gles, input, mixer, hide, callbacks, &error) ? std::string("started") : error;
    };
    const auto says = [](const std::string& text, const char* part) { return text.find(part) != std::string::npos; };

    CHECK(says(start(), "does not exist"));  // no translated code at all
    fs::create_directories(cache, ec);
    CHECK(says(start(), "No pre-translated"));
    add_part("bb", 0x00400000U, hash, 0, 2);
    add_part("msvcp140", 0x10000000U, hash, 0, 1);
    add_part("vcruntime140", 0x10100000U, hash, 0, 1);
    CHECK(says(start(), "incomplete (1 of 2)"));
    add_part("bb", 0x00400000U, hash, 1, 2);
    std::vector<Notice> notices;
    CHECK(start(&notices) == "started");
    // The made-up game is no version that was tried, and the stand-ins do not say which translator made them.
    CHECK(notices == (std::vector<Notice>{Notice::unknown_game, Notice::old_translation}));
    add_part("bb", 0x00400000U, hash + 1U, 1, 2);  // made from another copy of the game
    CHECK(says(start(), "does not match this game copy"));
    add_part("bb", 0x00400000U, hash, 1, 2, obs::recomp::kTranslationAbi + 1U);
    CHECK(says(start(), "does not match this game copy"));

    write_bytes(root / "win32" / "BattleBrothers.exe", obs::test::make_synthetic_pe32(true, false));
    CHECK(says(start(), "DRM-protected"));
    write_bytes(root / "win32" / "BattleBrothers.exe", {'n', 'o'});
    CHECK(says(start(), "Invalid PE32"));
    fs::remove_all(root, ec);
}

}  // namespace

int main() {
    test_coui_asset_archive();
    test_coui_file_names();
    test_coherent_bidirectional_js_call_marshaling();
    test_drawn_cursor_is_hidden();
    test_guest_session_clean_validation();
    test_guest_session_start();
    if (g_failures != 0) {
        std::fprintf(stderr, "m8_android_runtime_test: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("m8_android_runtime_test: ALL PASSED\n");
    return 0;
}
