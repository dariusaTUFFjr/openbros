// M4 `CoherentUIGT.dll` v1.11.0.0 C++ ABI & WebView Bridge Test Suite.
//
// Verifies:
//   1. All 34 `CoherentUIGT.dll` IAT imports bind cleanly with exact 32-bit cdecl/thiscall
//      stack cleanup.
//   2. `InitializeUIGTSystem` -> `UISystem::CreateView` (+0x04) -> `View::BindCall` (+0xBC)
//      for all 6 real Battle Brothers `engine.call` hooks (`registerScreen`, `registrationFinished`,
//      `logText`, `asyncCallSQ`, `callSQ`, `openURL`).
//   3. `View::GetBinder` (+0x100) -> `Binder::BeginEvent` (+0x74), `Bind(const char*)` (+0x14),
//      `Bind(float)` (+0x1C), `Bind(int32)` (+0x3C), `Bind(bool)` (+0x40), `BindNull()` (+0x94),
//      nested `ArrayBegin`/`ArrayEnd` (+0x9C/+0xA0), `MapBegin`/`MapEnd` (+0xA4/+0xA8), and
//      `EndEvent()` (+0x78) produce exact valid JSON for `ui/screens.js`.
//   4. `URLParse` on `coui://ui/main.html` and `set_ui_scale(1.25f)` event delivery.

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <thread>
#include <vector>

#include "obs/recomp/cpu_state.h"
#include "obs/recomp/guest_arena.h"
#include "obs/recomp/guest_heap.h"
#include "obs/recomp/runtime.h"
#include "obs/recomp/shim_coherent_uigt.h"
#include "obs/recomp/teb32.h"

namespace {

int g_failures = 0;

#define CHECK(cond)                                                                         \
    do {                                                                                    \
        if (!(cond)) {                                                                      \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);            \
            ++g_failures;                                                                   \
        }                                                                                   \
    } while (0)

std::uint32_t f32_bits(float f) noexcept {
    std::uint32_t u = 0U;
    std::memcpy(&u, &f, sizeof(u));
    return u;
}

void call_cdecl_iat(obs::recomp::Runtime& rt, obs::recomp::CpuState& cpu,
                    std::uint32_t slot_va, const std::vector<std::uint32_t>& args) {
    auto& arena = rt.arena();
    const std::uint32_t sp_before = cpu.gpr[4];
    for (auto it = args.rbegin(); it != args.rend(); ++it) {
        cpu.gpr[4] -= 4U;
        arena.write<std::uint32_t>(cpu.gpr[4], *it);
    }
    cpu.gpr[4] -= 4U;
    arena.write<std::uint32_t>(cpu.gpr[4], 0x0040DEADU);
    rt.hooks()->import_call(&cpu, slot_va);
    CHECK(cpu.eip == 0x0040DEADU);
    cpu.gpr[4] += static_cast<std::uint32_t>(args.size()) * 4U;
    CHECK(cpu.gpr[4] == sp_before);
}

void call_thiscall_vtable(obs::recomp::Runtime& rt, obs::recomp::CpuState& cpu,
                          obs::recomp::GuestAddr obj_va, std::uint32_t byte_off,
                          const std::vector<std::uint32_t>& args) {
    auto& arena = rt.arena();
    const std::uint32_t sp_before = cpu.gpr[4];
    const std::uint32_t vtbl = arena.read<std::uint32_t>(obj_va);
    const std::uint32_t fn_va = arena.read<std::uint32_t>(vtbl + byte_off);
    CHECK(fn_va >= obs::recomp::Runtime::kSyntheticStubBase);
    for (auto it = args.rbegin(); it != args.rend(); ++it) {
        cpu.gpr[4] -= 4U;
        arena.write<std::uint32_t>(cpu.gpr[4], *it);
    }
    cpu.gpr[4] -= 4U;
    arena.write<std::uint32_t>(cpu.gpr[4], 0x0040DEADU);
    cpu.gpr[1] = obj_va;  // ECX = this
    rt.hooks()->dispatch(&cpu, fn_va);
    CHECK(cpu.eip == 0x0040DEADU);
    CHECK(cpu.gpr[4] == sp_before);
}

void test_coherent_uigt_abi_and_binder() {
    obs::recomp::GuestArena arena;
    CHECK(arena.init());
    obs::recomp::GuestHeap heap(arena);
    obs::recomp::Runtime rt(arena);
    obs::recomp::teb32::ProcessEnv32 proc(arena);
    obs::recomp::teb32::ThreadEnv32 thread{};
    CHECK(proc.create_thread(0x20000000U, 0x1FFF0000U, thread));

    obs::recomp::shim::CoherentUigtShim coherent(rt, heap);
    std::string loaded_url;
    coherent.on_load_url = [&](const std::string& u) { loaded_url = u; };

    const std::uint32_t iat_page = arena.alloc_region(0x1000U);
    const char* all_34_imports[] = {
        "InitializeUIGTSystem",
        "?URLParse@UIGT@Coherent@@YA_NPBDPAUURLComponent@12@11@Z",
        "??2IEventHandler@UIGT@Coherent@@SAPAXI@Z",
        "??3IEventHandler@UIGT@Coherent@@SAXPAX@Z",
        "??0ViewListener@UIGT@Coherent@@IAE@XZ",
        "??1ViewListener@UIGT@Coherent@@UAE@XZ",
        "??0ResourceHandler@UIGT@Coherent@@QAE@XZ",
        "??1ResourceHandler@UIGT@Coherent@@UAE@XZ",
        "??0ILogHandler@LoggingGT@Coherent@@QAE@XZ",
        "??1ILogHandler@LoggingGT@Coherent@@UAE@XZ",
        "?OnBindingModelCreated@ViewListener@UIGT@Coherent@@UAEXPBDAAUModelHandle@23@@Z",
        "?OnShouldLoadResourceRequest@ResourceHandler@UIGT@Coherent@@UAEXPBVResourceRequestUIGT@23@PAVLoadResourceResponseUIGT@23@@Z",
        "?OnModifyHeaders@ResourceHandler@UIGT@Coherent@@UAEXPAVResourceRequestUIGT@23@@Z",
        "?OnViewDestroyed@ViewListener@UIGT@Coherent@@UAEXXZ",
        "?OnFinishLoad@ViewListener@UIGT@Coherent@@UAEXPBD_N@Z",
        "?OnFailLoad@ViewListener@UIGT@Coherent@@UAEXPBD0_N@Z",
        "?OnStartLoading@ViewListener@UIGT@Coherent@@UAEXPBD_N@Z",
        "?OnNavigateTo@ViewListener@UIGT@Coherent@@UAEXPBD_N@Z",
        "?OnBindingsReleased@ViewListener@UIGT@Coherent@@UAEXXZ",
        "?OnCallback@ViewListener@UIGT@Coherent@@UAEXPBDABVEventArguments@23@@Z",
        "?OnAudioStreamCreated@ViewListener@UIGT@Coherent@@UAEXHHHM@Z",
        "?OnAudioStreamClosed@ViewListener@UIGT@Coherent@@UAEXH@Z",
        "?OnAudioStreamPlay@ViewListener@UIGT@Coherent@@UAEXH@Z",
        "?OnAudioStreamPause@ViewListener@UIGT@Coherent@@UAEXH@Z",
        "?OnAudioDataReceived@ViewListener@UIGT@Coherent@@UAEXHHPAPAMH@Z",
        "?OnAudioStreamEnded@ViewListener@UIGT@Coherent@@UAEXH@Z",
        "?OnTextInputTypeChanged@ViewListener@UIGT@Coherent@@UAEXW4TextInputControlType@23@@Z",
        "?OnCaretRectChanged@ViewListener@UIGT@Coherent@@UAEXHHII@Z",
        "?OnIMEShouldCancelComposition@ViewListener@UIGT@Coherent@@UAEXXZ",
        "?OnLiveViewSizeRequest@ViewListener@UIGT@Coherent@@UAEXPBDAAH1@Z",
        "?OnLiveViewActivate@ViewListener@UIGT@Coherent@@UAEXPBD_N@Z",
        "?OnCursorChanged@ViewListener@UIGT@Coherent@@UAEXW4CursorType@23@@Z",
        "?OnPerformanceAudit@ViewListener@UIGT@Coherent@@UAEXPBD@Z",
        "?OnCertificateError@ViewListener@UIGT@Coherent@@UAEXPAVCertificateResponse@23@PBD1_N@Z",
    };
    for (std::uint32_t i = 0; i < 34U; ++i) {
        CHECK(coherent.bind_iat(iat_page + i * 4U, all_34_imports[i]));
    }

    obs::recomp::CpuState cpu{};
    cpu.arena_base = arena.base_address();
    cpu.hooks = rt.hooks();
    cpu.teb = thread.teb_va;
    const auto sp_base = arena.alloc_region(0x10000U);
    cpu.gpr[4] = sp_base + 0x8000U;

    // 1. Test `URLParse("coui://ui/main.html", &scheme, &path, &query)`.
    const std::uint32_t url_va = heap.alloc_cstr("coui://ui/main.html");
    const std::uint32_t comp_va = heap.alloc(24U, true);
    call_cdecl_iat(rt, cpu, iat_page + 4U, {url_va, comp_va, comp_va + 8U, comp_va + 16U});
    CHECK(cpu.gpr[0] == 1U);
    const auto component = [&](std::uint32_t off) {
        const std::string rest = arena.read_cstr(arena.read<std::uint32_t>(comp_va + off));
        return rest.substr(0U, arena.read<std::uint32_t>(comp_va + off + 4U));
    };
    CHECK(component(0U) == "coui://");
    CHECK(component(8U) == "ui/main.html");
    CHECK(component(16U).empty());
    CHECK(arena.read<std::uint32_t>(comp_va + 8U) == url_va + 7U);  // the game copies from this pointer

    // 2. Test `InitializeUIGTSystem` -> `UISystem::CreateView(+0x04)` -> `View::BindCall(+0xBC)`.
    call_cdecl_iat(rt, cpu, iat_page + 0U, {0U, 0U, 5U, 0U, 0U});
    const std::uint32_t sys_va = cpu.gpr[0];
    CHECK(sys_va != 0U);

    call_thiscall_vtable(rt, cpu, sys_va, 0x04U, {0U, url_va, 0x12340000U});
    const std::uint32_t view_va = cpu.gpr[0];
    CHECK(view_va != 0U);
    CHECK(loaded_url == "coui://ui/main.html");

    const char* hooks[] = {"registerScreen", "registrationFinished", "logText", "asyncCallSQ", "callSQ", "openURL"};
    for (std::uint32_t i = 0; i < 6U; ++i) {
        call_cdecl_iat(rt, cpu, iat_page + 8U, {12U});  // IEventHandler::operator new(12)
        const std::uint32_t h_va = cpu.gpr[0];
        CHECK(h_va != 0U);
        call_thiscall_vtable(rt, cpu, view_va, 0xBCU, {heap.alloc_cstr(hooks[i]), h_va});
        CHECK(coherent.find_bound_handler(hooks[i]) == h_va);
    }

    // 3. Test `View::GetBinder(+0x100)` -> nested `callFromSQ` event serialization.
    call_thiscall_vtable(rt, cpu, view_va, 0x100U, {});
    const std::uint32_t binder_va = cpu.gpr[0];
    CHECK(binder_va != 0U);

    call_thiscall_vtable(rt, cpu, binder_va, 0x74U, {heap.alloc_cstr("callFromSQ"), 4U});
    call_thiscall_vtable(rt, cpu, binder_va, 0x14U, {heap.alloc_cstr("RootScreen")});
    call_thiscall_vtable(rt, cpu, binder_va, 0x14U, {heap.alloc_cstr("FPSModule")});
    call_thiscall_vtable(rt, cpu, binder_va, 0x14U, {heap.alloc_cstr("update")});
    call_thiscall_vtable(rt, cpu, binder_va, 0xA4U, {2U});  // MapBegin
    call_thiscall_vtable(rt, cpu, binder_va, 0x14U, {heap.alloc_cstr("fps")});
    call_thiscall_vtable(rt, cpu, binder_va, 0x3CU, {60U});
    call_thiscall_vtable(rt, cpu, binder_va, 0x14U, {heap.alloc_cstr("flags")});
    call_thiscall_vtable(rt, cpu, binder_va, 0x9CU, {3U});  // ArrayBegin
    call_thiscall_vtable(rt, cpu, binder_va, 0x40U, {1U});  // true
    call_thiscall_vtable(rt, cpu, binder_va, 0x1CU, {f32_bits(1.5f)});
    call_thiscall_vtable(rt, cpu, binder_va, 0x94U, {});    // null
    call_thiscall_vtable(rt, cpu, binder_va, 0xA0U, {});    // ArrayEnd
    call_thiscall_vtable(rt, cpu, binder_va, 0xA8U, {});    // MapEnd
    call_thiscall_vtable(rt, cpu, binder_va, 0x78U, {});    // EndEvent

    CHECK(coherent.triggered_events().size() == 1U);
    CHECK(coherent.triggered_events()[0].name == "callFromSQ");
    CHECK(coherent.triggered_events()[0].json_args ==
          "[\"RootScreen\",\"FPSModule\",\"update\",{\"fps\":60,\"flags\":[true,1.5,null]}]");

    // 4. Test `setUIScale` helper.
    coherent.set_ui_scale(1.25f);
    CHECK(coherent.triggered_events().size() == 2U);
    CHECK(coherent.triggered_events()[1].name == "setUIScale");
    CHECK(coherent.triggered_events()[1].json_args == "[1.250]");

    // 5. An event that starts while another one is being built must not mix with it.
    call_thiscall_vtable(rt, cpu, binder_va, 0x74U, {heap.alloc_cstr("outer"), 2U});
    call_thiscall_vtable(rt, cpu, binder_va, 0x3CU, {1U});
    call_thiscall_vtable(rt, cpu, binder_va, 0x74U, {heap.alloc_cstr("inner"), 1U});
    call_thiscall_vtable(rt, cpu, binder_va, 0x3CU, {5U});
    call_thiscall_vtable(rt, cpu, binder_va, 0x78U, {});
    call_thiscall_vtable(rt, cpu, binder_va, 0x3CU, {2U});
    call_thiscall_vtable(rt, cpu, binder_va, 0x78U, {});
    CHECK(coherent.triggered_events().size() == 4U);
    CHECK(coherent.triggered_events()[2].name == "inner");
    CHECK(coherent.triggered_events()[2].json_args == "[5]");
    CHECK(coherent.triggered_events()[3].name == "outer");
    CHECK(coherent.triggered_events()[3].json_args == "[1,2]");

    // 6. Leaving a campaign: the frame that shows the main menu ends only after the page has answered. Otherwise the
    // old world updates once more without its men, and an Ironman save is deleted.
    int answered = 0;
    static std::function<void(obs::recomp::CpuState&)> handle;
    handle = [&](obs::recomp::CpuState& s) {
        if (++answered == 1) {  // the loading screen covers the world: the game shows the main menu
            const auto call = [&](std::uint32_t off, const std::vector<std::uint32_t>& args) {
                obs::recomp::CpuState inner = s;
                inner.gpr[4] -= 0x100U;
                call_thiscall_vtable(rt, inner, binder_va, off, args);
            };
            call(0x74U, {heap.alloc_cstr("callFromSQ"), 4U});
            call(0x14U, {heap.alloc_cstr("MainMenuScreen")});
            call(0x14U, {heap.alloc_cstr("")});
            call(0x14U, {heap.alloc_cstr("show")});
            call(0x40U, {0U});
            call(0x78U, {});
        }
        rt.return_from_import(s, 4U);
    };
    const std::uint32_t handler_va = coherent.find_bound_handler("asyncCallSQ");
    const std::uint32_t handler_vtbl = heap.alloc(16U, true);
    constexpr std::uint32_t kInvoke = 0x00512340U;
    rt.replace(kInvoke, [](obs::recomp::CpuState* s) { handle(*s); });
    arena.write<std::uint32_t>(handler_vtbl + 4U, kInvoke);
    arena.write<std::uint32_t>(handler_va, handler_vtbl);
    std::thread page;
    coherent.on_trigger_event = [&](const std::string&, const std::string& args) {
        CHECK(args == "[\"MainMenuScreen\",\"\",\"show\",false]");
        page = std::thread([&] {
            std::this_thread::sleep_for(std::chrono::milliseconds(120));
            coherent.enqueue_js_call(2, "asyncCallSQ", "[18,\"onScreenShown\"]");
        });
    };
    coherent.enqueue_js_call(1, "asyncCallSQ", "[3,\"onScreenShown\"]");
    call_thiscall_vtable(rt, cpu, sys_va, 0x18U, {});
    CHECK(answered == 2);
    if (page.joinable()) page.join();

    // Another screen's answer does not end the wait, and the time in which the page cannot answer does not count.
    const auto tell = [&](const char* what, std::uint32_t slot, std::uint32_t value) {
        obs::recomp::CpuState inner = cpu;
        inner.gpr[4] -= 0x100U;
        call_thiscall_vtable(rt, inner, binder_va, 0x74U, {heap.alloc_cstr("callFromSQ"), 4U});
        call_thiscall_vtable(rt, inner, binder_va, 0x14U, {heap.alloc_cstr("MainMenuScreen")});
        call_thiscall_vtable(rt, inner, binder_va, 0x14U, {heap.alloc_cstr("")});
        call_thiscall_vtable(rt, inner, binder_va, 0x14U, {heap.alloc_cstr(what)});
        call_thiscall_vtable(rt, inner, binder_va, slot, {value});
        call_thiscall_vtable(rt, inner, binder_va, 0x78U, {});
    };
    coherent.on_trigger_event = nullptr;
    tell("onConnection", 0x3CU, 18U);
    CHECK(coherent.triggered_events().back().json_args == "[\"MainMenuScreen\",\"\",\"onConnection\",18]");
    bool stopped = false;
    std::atomic<bool> runs{false};
    coherent.on_no_main_menu = [&] { stopped = true; };
    coherent.page_runs = [&] { return runs.load(); };
    coherent.main_menu_patience = std::chrono::milliseconds(100);
    coherent.on_trigger_event = [&](const std::string&, const std::string&) {
        page = std::thread([&] {
            coherent.enqueue_js_call(5, "asyncCallSQ", "[180,\"onScreenShown\"]");
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
            coherent.enqueue_js_call(6, "asyncCallSQ", "[18,\"onScreenShown\"]");
        });
    };
    answered = 0;
    coherent.enqueue_js_call(4, "asyncCallSQ", "[3,\"onScreenShown\"]");
    call_thiscall_vtable(rt, cpu, sys_va, 0x18U, {});
    CHECK(answered == 3 && !stopped);
    if (page.joinable()) page.join();
    runs = true;

    // A page that never answers does not hold the game for ever, and other frames do not wait at all.
    coherent.on_trigger_event = nullptr;
    coherent.main_menu_patience = std::chrono::milliseconds(60);
    answered = 0;
    coherent.enqueue_js_call(3, "asyncCallSQ", "[3,\"onScreenShown\"]");
    call_thiscall_vtable(rt, cpu, sys_va, 0x18U, {});
    CHECK(answered == 1 && stopped);
    coherent.main_menu_patience = std::chrono::hours(1);
    call_thiscall_vtable(rt, cpu, sys_va, 0x18U, {});
    CHECK(answered == 1);
}

}  // namespace

int main() {
    test_coherent_uigt_abi_and_binder();
    if (g_failures != 0) {
        std::fprintf(stderr, "m4_coherent_test: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("m4_coherent_test: ALL PASSED\n");
    return 0;
}
