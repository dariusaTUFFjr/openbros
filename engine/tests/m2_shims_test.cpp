// M2 unit tests covering GuestHeap, 32-bit FS:[0] SEH (RaiseException / RtlUnwind),
// Ucrt32Shim (heap, SSE2 libm, x87 _CI*, cdecl math, printf, strings), and Win32Shim
// (real filesystem CreateFileA/ReadFile/FindFirstFileA, SHGetFolderPathA, EnumDisplaySettingsW,
// CreateWindowExW, wglCreateContext).

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <unordered_map>

#include "obs/platform/big_stack_thread.h"
#include "obs/recomp/cpu_state.h"
#include "obs/recomp/guest_arena.h"
#include "obs/recomp/guest_heap.h"
#include "obs/recomp/native_crt.h"
#include "obs/recomp/runtime.h"
#include "obs/recomp/seh32.h"
#include "obs/recomp/shim_ucrt32.h"
#include "obs/recomp/shim_win32.h"
#include "obs/recomp/teb32.h"

namespace {

int g_failures = 0;
void check(bool cond, const char* expr, int line) {
    if (!cond) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, expr);
        ++g_failures;
    }
}
#define CHECK(x) check(static_cast<bool>(x), #x, __LINE__)

static int g_seh_handler_calls = 0;
static std::uint32_t g_seh_last_code = 0U;

void fake_guest_seh_handler(obs::recomp::CpuState* s) {
    auto* rt = static_cast<obs::recomp::Runtime*>(s->hooks->context);
    const std::uint32_t rec_va = rt->stack_arg32(*s, 0U);
    g_seh_last_code = rt->arena().read<std::uint32_t>(rec_va);
    ++g_seh_handler_calls;
    s->gpr[0] = obs::recomp::seh32::kExceptionContinueExecution;
    rt->return_from_import(*s, 0U);  // cdecl
}

void call_import(obs::recomp::Runtime& rt, obs::recomp::CpuState& cpu, std::uint32_t slot,
                 std::initializer_list<std::uint32_t> args) {
    auto& a = rt.arena();
    std::vector<std::uint32_t> rev(args.begin(), args.end());
    for (auto it = rev.rbegin(); it != rev.rend(); ++it) {
        cpu.gpr[4] -= 4U;
        a.write<std::uint32_t>(cpu.gpr[4], *it);
    }
    cpu.gpr[4] -= 4U;
    a.write<std::uint32_t>(cpu.gpr[4], 0x00401234U);
    cpu.hooks->import_call(&cpu, slot);
}

void test_heap_and_ucrt_and_seh() {
    obs::recomp::GuestArena arena;
    CHECK(arena.init());
    obs::recomp::GuestHeap heap(arena);
    obs::recomp::Runtime rt(arena);
    obs::recomp::teb32::ProcessEnv32 proc(arena);
    obs::recomp::teb32::ThreadEnv32 thread{};
    CHECK(proc.create_thread(0x20000000U, 0x1FFF0000U, thread));

    obs::recomp::shim::Ucrt32Shim ucrt(rt, heap);

    // Heap alloc / realloc / free.
    const auto p1 = heap.alloc(128U, true);
    CHECK(p1 != 0U && (p1 & 15U) == 0U);
    CHECK(arena.write<std::uint32_t>(p1, 0xCAFEBABEU));
    const auto p2 = heap.realloc(p1, 512U);
    CHECK(p2 != 0U && arena.read<std::uint32_t>(p2) == 0xCAFEBABEU);
    heap.free(p2);

    // A freed list node keeps its contents for a while, and is reused in the end.
    const auto node = heap.alloc(16U);
    arena.write<std::uint32_t>(node, 0x1234U);
    heap.free(node);
    for (int i = 0; i < 1000; ++i) heap.free(heap.alloc(16U));
    CHECK(arena.read<std::uint32_t>(node) == 0x1234U);
    bool reused = false;
    for (int i = 0; i < 10000 && !reused; ++i) {
        const auto p = heap.alloc(16U);
        reused = p == node;
        heap.free(p);
    }
    CHECK(reused && arena.read<std::uint32_t>(node) == 0U);

    // UCRT SSE2 libm (`_libm_sse2_sin_precise`) + x87 `_CIatan2` + `__stdio_common_vsprintf`.
    CHECK(ucrt.bind(0x00600000U, "_libm_sse2_sin_precise"));
    CHECK(ucrt.bind(0x00600004U, "_CIatan2"));
    CHECK(ucrt.bind(0x00600008U, "__stdio_common_vsprintf"));

    obs::recomp::CpuState cpu{};
    cpu.arena_base = arena.base_address();
    cpu.hooks = rt.hooks();
    cpu.teb = thread.teb_va;
    const auto sp_base = arena.alloc_region(0x10000U);
    cpu.gpr[4] = sp_base + 0x8000U;

    const double half_pi = 1.5707963267948966;
    std::memcpy(cpu.xmm[0], &half_pi, 8U);
    call_import(rt, cpu, 0x00600000U, {});
    double sin_res = 0.0;
    std::memcpy(&sin_res, cpu.xmm[0], 8U);
    CHECK(std::fabs(sin_res - 1.0) < 1e-9);

    obs::recomp::fpu_push(cpu, 1.0);  // y = ST(1)
    obs::recomp::fpu_push(cpu, 1.0);  // x = ST(0)
    call_import(rt, cpu, 0x00600004U, {});
    CHECK(std::fabs(obs::recomp::fpu_pop(cpu) - 0.7853981633974483) < 1e-9);

    // Format guest printf with int + string args.
    const auto buf_va = heap.alloc(128U, true);
    const auto fmt_va = heap.alloc_cstr("Day %d: %s");
    const auto name_va = heap.alloc_cstr("BattleBros");
    const auto va_list = heap.alloc(16U, true);
    arena.write<std::uint32_t>(va_list + 0U, 42U);
    arena.write<std::uint32_t>(va_list + 4U, name_va);
    call_import(rt, cpu, 0x00600008U, {0U, 0U, buf_va, 128U, fmt_va, 0U, va_list});
    cpu.gpr[4] += 28U;  // cdecl caller cleanup
    CHECK(arena.read_cstr(buf_va) == "Day 42: BattleBros");

    // Precision limits how much of an unterminated string is read; `*` takes it from the arguments.
    arena.write<std::uint32_t>(va_list + 0U, 3U);
    arena.write<std::uint32_t>(va_list + 4U, name_va);
    arena.write<std::uint32_t>(va_list + 8U, 7U);
    call_import(rt, cpu, 0x00600008U, {0U, 0U, buf_va, 128U, heap.alloc_cstr("[%.*s|%04d]"), 0U, va_list});
    cpu.gpr[4] += 28U;
    CHECK(arena.read_cstr(buf_va) == "[Bat|0007]");

    CHECK(ucrt.bind(0x0060000CU, "__stdio_common_vsscanf"));
    const auto num_va = heap.alloc(8U, true);
    const auto word_va = heap.alloc(32U, true);
    arena.write<std::uint32_t>(va_list + 0U, num_va);
    arena.write<std::uint32_t>(va_list + 4U, word_va);
    arena.write<std::uint32_t>(va_list + 8U, num_va + 4U);
    call_import(rt, cpu, 0x0060000CU,
                {0U, 0U, heap.alloc_cstr("-17 wolf 2.5"), 0xFFFFFFFFU, heap.alloc_cstr("%d %s %f"), 0U, va_list});
    cpu.gpr[4] += 28U;
    CHECK(cpu.gpr[0] == 3U);
    CHECK(arena.read<std::int32_t>(num_va) == -17);
    CHECK(arena.read_cstr(word_va) == "wolf");
    CHECK(arena.read<float>(num_va + 4U) == 2.5f);

    // 32-bit FS:[0] SEH RaiseException walks chain and invokes registered guest handler.
    const obs::recomp::FnRow rows[] = {{0x00405555U, 0U, &fake_guest_seh_handler}};
    rt.add_table(rows, 1U);
    const auto node_va = heap.alloc(16U, true);
    arena.write<std::uint32_t>(node_va + 0U, obs::recomp::teb32::kSehChainEnd);
    arena.write<std::uint32_t>(node_va + 4U, 0x00405555U);
    arena.write<std::uint32_t>(thread.teb_va + obs::recomp::teb32::tebo::seh_head, node_va);

    obs::recomp::shim::Win32Config cfg{};
    obs::recomp::shim::Win32Shim win32(rt, heap, proc, cfg);
    CHECK(win32.bind(0x00600010U, "KERNEL32.dll", "RaiseException"));
    call_import(rt, cpu, 0x00600010U, {0xE06D7363U, 0U, 0U, 0U});
    CHECK(g_seh_handler_calls == 1);
    CHECK(g_seh_last_code == 0xE06D7363U);
}

int g_wnd_creates = 0;
int g_wnd_messages = 0;
std::uint32_t g_wnd_create_param = 0U;

void fake_wnd_proc(obs::recomp::CpuState* s) {
    auto* rt = static_cast<obs::recomp::Runtime*>(s->hooks->context);
    const std::uint32_t msg = rt->stack_arg32(*s, 1U);
    if (msg == 0x0001U) {  // WM_CREATE: lParam -> CREATESTRUCT, whose first field is lpCreateParams
        ++g_wnd_creates;
        g_wnd_create_param = rt->arena().read<std::uint32_t>(rt->stack_arg32(*s, 3U));
    }
    if (msg == 0x0405U) ++g_wnd_messages;
    s->gpr[0] = msg == 0x0405U ? rt->stack_arg32(*s, 2U) + 1U : 0U;
    rt->return_from_import(*s, 16U);  // stdcall, 4 arguments
}

void test_native_crt() {
    obs::recomp::GuestArena arena;
    std::string err;
    CHECK(arena.init(&err));
    obs::recomp::Runtime rt(arena);
    const std::uint32_t mem = arena.alloc_region(65536U, &err);
    const std::uint32_t top = mem + 60000U;
    obs::recomp::CpuState cpu{};
    cpu.arena_base = arena.base_address();
    cpu.hooks = rt.hooks();
    const std::unordered_map<std::string, std::uint32_t> names = {
        {"memcpy", 0x10101000U}, {"memmove", 0x10101010U}, {"memset", 0x10101020U}, {"memchr", 0x10101030U},
        {"strchr", 0x10101040U}, {"strrchr", 0x10101050U}, {"strstr", 0x10101060U}, {"memcmp", 0x10101070U},
        {"_purecall", 0x10101080U}};
    obs::recomp::native_crt::install(rt, names);
    CHECK(rt.function_count() == 8U);
    const obs::recomp::FnRow later{0x10101000U, 0U, &fake_guest_seh_handler};
    rt.add_table(&later, 1U);  // the translated version must not replace the native one
    const auto call = [&](const char* name, std::uint32_t a, std::uint32_t b, std::uint32_t c) {
        cpu.gpr[4] = top;
        arena.write<std::uint32_t>(top, 0x00401234U);
        arena.write<std::uint32_t>(top + 4U, a);
        arena.write<std::uint32_t>(top + 8U, b);
        arena.write<std::uint32_t>(top + 12U, c);
        cpu.hooks->dispatch(&cpu, names.at(name));
        CHECK(cpu.eip == 0x00401234U && cpu.gpr[4] == top + 4U);
        return cpu.gpr[0];
    };
    const char text[] = "banner, brother, battle";
    std::memcpy(arena.guest_ptr(mem), text, sizeof(text));
    CHECK(call("memcpy", mem + 100U, mem, sizeof(text)) == mem + 100U);
    CHECK(arena.read_cstr(mem + 100U) == text);
    CHECK(call("memmove", mem + 102U, mem + 100U, 6U) == mem + 102U);
    CHECK(arena.read_cstr(mem + 100U, 8U) == "babanner");
    CHECK(call("memcpy", 0U, 0U, 0U) == 0U);
    CHECK(call("memset", mem + 200U, 0x1FFU, 5U) == mem + 200U);
    CHECK(arena.read<std::uint32_t>(mem + 201U) == 0xFFFFFFFFU && arena.read<std::uint8_t>(mem + 205U) == 0U);
    CHECK(call("memchr", mem, 'r', 10U) == mem + 5U);
    CHECK(call("memchr", mem, 'z', 10U) == 0U);
    CHECK(call("strchr", mem, ',', 0U) == mem + 6U);
    CHECK(call("strchr", mem, 0U, 0U) == mem + sizeof(text) - 1U);
    CHECK(call("strrchr", mem, 'b', 0U) == mem + 17U);
    CHECK(call("strrchr", mem, 'z', 0U) == 0U);
    arena.write<std::uint32_t>(mem + 300U, 0x00746162U);  // "bat"
    CHECK(call("strstr", mem, mem + 300U, 0U) == mem + 17U);
    CHECK(call("memcmp", mem, mem + 8U, 3U) == 0xFFFFFFFFU);
    CHECK(call("memcmp", mem, mem, 9U) == 0U);
}

void test_window_procedure() {
    obs::recomp::GuestArena arena;
    CHECK(arena.init());
    obs::recomp::GuestHeap heap(arena);
    obs::recomp::Runtime rt(arena);
    obs::recomp::teb32::ProcessEnv32 proc(arena);
    obs::recomp::teb32::ThreadEnv32 thread{};
    CHECK(proc.create_thread(0x20000000U, 0x1FFF0000U, thread));
    obs::recomp::shim::Win32Shim win32(rt, heap, proc, {});
    CHECK(win32.bind(0x00602000U, "USER32.dll", "RegisterClassW"));
    CHECK(win32.bind(0x00602004U, "USER32.dll", "CreateWindowExW"));
    CHECK(win32.bind(0x00602008U, "USER32.dll", "SendMessageW"));
    CHECK(win32.bind(0x0060200CU, "KERNEL32.dll", "SetFilePointerEx"));
    static const obs::recomp::FnRow row{0x00406666U, 0U, &fake_wnd_proc};
    rt.add_table(&row, 1U);

    obs::recomp::CpuState cpu{};
    cpu.arena_base = arena.base_address();
    cpu.hooks = rt.hooks();
    cpu.teb = thread.teb_va;
    cpu.gpr[4] = arena.alloc_region(0x10000U) + 0x8000U;
    const std::uint32_t esp = cpu.gpr[4];

    const auto cls = heap.alloc(40U, true);
    arena.write<std::uint32_t>(cls + 4U, 0x00406666U);  // lpfnWndProc
    call_import(rt, cpu, 0x00602000U, {cls});
    CHECK(cpu.gpr[0] != 0U);
    call_import(rt, cpu, 0x00602004U, {0U, 0U, 0U, 0U, 0U, 0U, 640U, 480U, 0U, 0U, 0U, 0xABCD0123U});
    const std::uint32_t hwnd = cpu.gpr[0];
    CHECK(hwnd != 0U);
    CHECK(g_wnd_creates == 1);
    CHECK(g_wnd_create_param == 0xABCD0123U);
    call_import(rt, cpu, 0x00602008U, {hwnd, 0x0405U, 41U, 0U});
    CHECK(cpu.gpr[0] == 42U);
    CHECK(g_wnd_messages == 1);
    // The 64-bit distance takes two stack slots: 5 slots leave the stack.
    call_import(rt, cpu, 0x0060200CU, {0x9999U, 0U, 0U, 0U, 0U});
    CHECK(cpu.gpr[4] == esp);
}

// The game's achievement and statistics calls, with the arguments it pushes (0x5065e0..0x50670b, 0x49c140).
void test_offline_galaxy_stats() {
    obs::recomp::GuestArena arena;
    CHECK(arena.init());
    obs::recomp::GuestHeap heap(arena);
    obs::recomp::Runtime rt(arena);
    obs::recomp::teb32::ProcessEnv32 proc(arena);
    obs::recomp::shim::Win32Shim win32(rt, heap, proc, {});
    CHECK(win32.bind(0x00603000U, "Galaxy.dll", "?GetInstance@GalaxyFactory@api@galaxy@@SAPAVIGalaxy@23@XZ"));
    obs::recomp::CpuState cpu{};
    cpu.arena_base = arena.base_address();
    cpu.hooks = rt.hooks();
    cpu.gpr[4] = arena.alloc_region(0x10000U) + 0x8000U;
    const std::uint32_t esp = cpu.gpr[4];
    const auto call = [&](std::uint32_t object, std::uint32_t slot, std::uint32_t args) {
        CHECK(object != 0U);
        cpu.gpr[4] = esp - 4U * args - 4U;
        arena.write<std::uint32_t>(cpu.gpr[4], 0x00401234U);
        rt.hooks()->dispatch(&cpu, arena.read<std::uint32_t>(arena.read<std::uint32_t>(object) + slot));
        CHECK(cpu.eip == 0x00401234U && cpu.gpr[4] == esp);
        return cpu.gpr[0];
    };
    call_import(rt, cpu, 0x00603000U, {});
    const std::uint32_t galaxy = cpu.gpr[0];
    const std::uint32_t stats = call(galaxy, 0x28U, 0U);
    CHECK(call(stats, 0x04U, 2U) == 0U);  // RequestUserStatsAndAchievements
    CHECK(call(stats, 0x08U, 3U) == 0U);  // GetStatInt
    CHECK(call(stats, 0x10U, 2U) == 0U);  // SetStatInt
    CHECK(call(stats, 0x1CU, 5U) == 0U);  // GetAchievement
    CHECK(call(stats, 0x20U, 1U) == 0U);  // SetAchievement
    CHECK(call(stats, 0x28U, 0U) == 0U);  // StoreStatsAndAchievements
}

int g_worker_arg = 0;

void fake_worker(obs::recomp::CpuState* s) {
    auto* rt = static_cast<obs::recomp::Runtime*>(s->hooks->context);
    g_worker_arg = static_cast<int>(rt->stack_arg32(*s, 0U));
    rt->return_from_import(*s, 4U);  // stdcall, 1 argument
}

// Worker threads: start and end are reported, and a wait for several events ends with the signal itself.
void test_guest_threads_and_waits() {
    using Clock = std::chrono::steady_clock;
    obs::recomp::GuestArena arena;
    CHECK(arena.init());
    obs::recomp::GuestHeap heap(arena);
    obs::recomp::Runtime rt(arena);
    obs::recomp::teb32::ProcessEnv32 proc(arena);
    obs::recomp::teb32::ThreadEnv32 thread{};
    CHECK(proc.create_thread(0x20000000U, 0x1FFF0000U, thread));
    obs::recomp::shim::Win32Shim win32(rt, heap, proc, {});
    CHECK(win32.bind(0x00604000U, "KERNEL32.dll", "CreateEventA"));
    CHECK(win32.bind(0x00604004U, "KERNEL32.dll", "SetEvent"));
    CHECK(win32.bind(0x00604008U, "KERNEL32.dll", "WaitForMultipleObjects"));
    CHECK(win32.bind(0x0060400CU, "KERNEL32.dll", "Sleep"));
    static const obs::recomp::FnRow row{0x00407777U, 0U, &fake_worker};
    rt.add_table(&row, 1U);

    const auto make_cpu = [&] {
        obs::recomp::CpuState cpu{};
        cpu.arena_base = arena.base_address();
        cpu.hooks = rt.hooks();
        cpu.teb = thread.teb_va;
        cpu.gpr[4] = arena.alloc_region(0x10000U) + 0x8000U;
        return cpu;
    };
    auto cpu = make_cpu();
    auto other = make_cpu();
    const std::uint32_t handles = heap.alloc(8U, true);
    call_import(rt, cpu, 0x00604000U, {0U, 0U, 0U, 0U});  // auto-reset
    const std::uint32_t first = cpu.gpr[0];
    call_import(rt, cpu, 0x00604000U, {0U, 1U, 0U, 0U});  // manual reset
    const std::uint32_t second = cpu.gpr[0];
    arena.write<std::uint32_t>(handles, first);
    arena.write<std::uint32_t>(handles + 4U, second);

    // Nothing signalled: the time runs out.
    auto start = Clock::now();
    call_import(rt, cpu, 0x00604008U, {2U, handles, 0U, 20U});
    CHECK(cpu.gpr[0] == 0x102U && Clock::now() - start >= std::chrono::milliseconds(20));
    // A signal from another thread ends an endless wait; the auto-reset event is used up by it.
    std::thread setter([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        call_import(rt, other, 0x00604004U, {first});
    });
    call_import(rt, cpu, 0x00604008U, {2U, handles, 0U, 0xFFFFFFFFU});
    CHECK(cpu.gpr[0] == 0U);
    setter.join();
    call_import(rt, cpu, 0x00604008U, {2U, handles, 0U, 0U});
    CHECK(cpu.gpr[0] == 0x102U);
    // A manual-reset event stays signalled.
    call_import(rt, cpu, 0x00604004U, {second});
    for (int i = 0; i < 2; ++i) {
        call_import(rt, cpu, 0x00604008U, {2U, handles, 0U, 0xFFFFFFFFU});
        CHECK(cpu.gpr[0] == 1U);
    }
    for (int i = 0; i < 5; ++i) call_import(rt, cpu, 0x0060400CU, {0U});  // the game's `while (busy) Sleep(0)`

    std::atomic<int> started{0};
    std::atomic<int> ended{0};
    win32.on_guest_thread = [&](bool running) { (running ? started : ended).fetch_add(1); };
    const std::uint32_t worker = win32.spawn_guest_thread(0x00407777U, 42U);
    CHECK(worker != 0U);
    arena.write<std::uint32_t>(handles, worker);
    call_import(rt, cpu, 0x00604008U, {1U, handles, 0U, 0xFFFFFFFFU});
    CHECK(cpu.gpr[0] == 0U && g_worker_arg == 42 && started == 1 && ended == 1);

    // The end of the session ends a wait that nothing would signal.
    std::thread stopper([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        win32.wake_all();
    });
    arena.write<std::uint32_t>(handles, first);
    call_import(rt, cpu, 0x00604008U, {1U, handles, 0U, 0xFFFFFFFFU});
    stopper.join();
}

void test_win32_fs_and_window_wgl() {
    const auto tmp = std::filesystem::temp_directory_path() / "openbros_m2_test";
    std::error_code ec;
    std::filesystem::remove_all(tmp, ec);
    std::filesystem::create_directories(tmp / "install" / "data", ec);
    {
        std::ofstream f(tmp / "install" / "data" / "data_001.dat", std::ios::binary);
        f << "PK_TEST_ARCHIVE";
    }

    obs::recomp::GuestArena arena;
    CHECK(arena.init());
    obs::recomp::GuestHeap heap(arena);
    obs::recomp::Runtime rt(arena);
    obs::recomp::teb32::ProcessEnv32 proc(arena);
    obs::recomp::teb32::ThreadEnv32 thread{};
    CHECK(proc.create_thread(0x20000000U, 0x1FFF0000U, thread));

    obs::recomp::shim::Win32Config cfg{};
    cfg.install_host_dir = (tmp / "install").string();
    cfg.user_docs_host_dir = (tmp / "docs").string();
    cfg.display_width = 2412U;
    cfg.display_height = 1080U;
    obs::recomp::shim::Win32Shim win32(rt, heap, proc, cfg);

    bool wgl_reached = false;
    win32.on_wgl_create_context = [&]() { wgl_reached = true; };

    CHECK(win32.bind(0x00601000U, "KERNEL32.dll", "CreateFileA"));
    CHECK(win32.bind(0x00601004U, "KERNEL32.dll", "ReadFile"));
    CHECK(win32.bind(0x00601008U, "KERNEL32.dll", "CloseHandle"));
    CHECK(win32.bind(0x0060100CU, "KERNEL32.dll", "FindFirstFileA"));
    CHECK(win32.bind(0x00601010U, "SHELL32.dll", "SHGetFolderPathA"));
    CHECK(win32.bind(0x00601014U, "USER32.dll", "GetClientRect"));
    CHECK(win32.bind(0x00601018U, "OPENGL32.dll", "wglCreateContext"));

    obs::recomp::CpuState cpu{};
    cpu.arena_base = arena.base_address();
    cpu.hooks = rt.hooks();
    cpu.teb = thread.teb_va;
    const auto sp_base = arena.alloc_region(0x10000U);
    cpu.gpr[4] = sp_base + 0x8000U;

    // Open `C:\BattleBrothers\data\data_001.dat` and read it back.
    const auto path_va = heap.alloc_cstr("C:\\BattleBrothers\\data\\DATA_001.DAT");
    call_import(rt, cpu, 0x00601000U, {path_va, 0x80000000U, 1U, 0U, 3U, 0x80U, 0U});
    const std::uint32_t handle = cpu.gpr[0];
    CHECK(handle != 0xFFFFFFFFU);

    const auto rbuf = heap.alloc(64U, true);
    const auto rcnt = heap.alloc(4U, true);
    call_import(rt, cpu, 0x00601004U, {handle, rbuf, 15U, rcnt, 0U});
    CHECK(cpu.gpr[0] == 1U);
    CHECK(arena.read<std::uint32_t>(rcnt) == 15U);
    CHECK(arena.read_cstr(rbuf) == "PK_TEST_ARCHIVE");
    call_import(rt, cpu, 0x00601008U, {handle});

    // FindFirstFileA wildcard discovery.
    const auto mask_va = heap.alloc_cstr("C:\\BattleBrothers\\data\\*.dat");
    const auto fd_va = heap.alloc(320U, true);
    call_import(rt, cpu, 0x0060100CU, {mask_va, fd_va});
    CHECK(cpu.gpr[0] != 0xFFFFFFFFU);
    CHECK(arena.read_cstr(fd_va + 44U) == "data_001.dat");

    // SHGetFolderPathA + widescreen GetClientRect (2412x1080) + wglCreateContext.
    const auto docs_va = heap.alloc(260U, true);
    call_import(rt, cpu, 0x00601010U, {0U, 5U, 0U, 0U, docs_va});
    CHECK(arena.read_cstr(docs_va) == "C:\\Users\\Player\\Documents");

    const auto rect_va = heap.alloc(16U, true);
    call_import(rt, cpu, 0x00601014U, {0x00010001U, rect_va});
    CHECK(arena.read<std::int32_t>(rect_va + 8U) == 2412);
    CHECK(arena.read<std::int32_t>(rect_va + 12U) == 1080);

    call_import(rt, cpu, 0x00601018U, {0x00020001U});
    CHECK(wgl_reached);

    std::filesystem::remove_all(tmp, ec);
}

void test_pe_tls_and_indirect_iat_stub() {
    obs::recomp::GuestArena arena;
    CHECK(arena.init());
    obs::recomp::GuestHeap heap(arena);
    obs::recomp::Runtime rt(arena);
    obs::recomp::teb32::ProcessEnv32 proc(arena);
    obs::recomp::teb32::ThreadEnv32 thread{};
    CHECK(proc.create_thread(0x20000000U, 0x1FFF0000U, thread));

    // 1. Verify PE32 IMAGE_TLS_DIRECTORY32 template copy (e.g. MSVC `_Init_thread_epoch = INT32_MIN`).
    const std::uint32_t raw_tls = arena.alloc_region(0x1000U);
    const std::uint32_t idx_va = raw_tls + 0x100U;
    const std::uint32_t dir_va = raw_tls + 0x200U;
    arena.write<std::int32_t>(raw_tls + 0x04U, static_cast<std::int32_t>(0x80000000U));  // INT32_MIN
    arena.write<std::uint32_t>(dir_va + 0x00U, raw_tls);          // StartAddressOfRawData
    arena.write<std::uint32_t>(dir_va + 0x04U, raw_tls + 0x10U);  // EndAddressOfRawData
    arena.write<std::uint32_t>(dir_va + 0x08U, idx_va);           // AddressOfIndex
    arena.write<std::uint32_t>(dir_va + 0x0CU, 0U);               // AddressOfCallBacks
    arena.write<std::uint32_t>(dir_va + 0x10U, 0x20U);            // SizeOfZeroFill
    CHECK(proc.attach_pe_tls(thread.teb_va, dir_va));

    const std::uint32_t assigned_idx = arena.read<std::uint32_t>(idx_va);
    const std::uint32_t tls_array = arena.read<std::uint32_t>(thread.teb_va + obs::recomp::teb32::tebo::tls_pointer);
    const std::uint32_t tls_block = arena.read<std::uint32_t>(tls_array + assigned_idx * 4U);
    CHECK(tls_block != 0U);
    CHECK(arena.read<std::int32_t>(tls_block + 0x04U) == static_cast<std::int32_t>(0x80000000U));

    // 2. Verify committed IAT slot receives a synthetic stub VA that dispatches via hook_dispatch.
    const std::uint32_t iat_page = arena.alloc_region(0x1000U);
    const std::uint32_t slot_va = iat_page + 0x10U;
    obs::recomp::shim::Win32Config cfg{};
    obs::recomp::shim::Win32Shim win32(rt, heap, proc, cfg);
    CHECK(win32.bind(slot_va, "OPENGL32.dll", "glGetIntegerv"));
    const std::uint32_t stub_va = arena.read<std::uint32_t>(slot_va);
    CHECK(stub_va >= obs::recomp::Runtime::kSyntheticStubBase);

    obs::recomp::CpuState cpu{};
    cpu.arena_base = arena.base_address();
    cpu.hooks = rt.hooks();
    cpu.teb = thread.teb_va;
    const auto sp_base = arena.alloc_region(0x10000U);
    cpu.gpr[4] = sp_base + 0x8000U;
    const std::uint32_t major_va = heap.alloc(4U, true);
    cpu.gpr[4] -= 4U; arena.write<std::uint32_t>(cpu.gpr[4], major_va);
    cpu.gpr[4] -= 4U; arena.write<std::uint32_t>(cpu.gpr[4], 0x821BU);  // GL_MAJOR_VERSION
    cpu.gpr[4] -= 4U; arena.write<std::uint32_t>(cpu.gpr[4], 0x0040DEADU);
    rt.hooks()->dispatch(&cpu, stub_va);
    CHECK(cpu.eip == 0x0040DEADU);
    CHECK(arena.read<std::int32_t>(major_va) == 3);
}

// More host stack than `std::thread` gets on Linux (8 MiB) or Android (1 MiB).
void test_big_stack_thread() {
    int touched = 0;
    obs::platform::BigStackThread t([&touched] {
        volatile char deep[12U * 1024U * 1024U];
        for (std::size_t i = sizeof(deep); i > 0U; i -= 4096U) {
            deep[i - 1U] = 1;
            touched += deep[i - 1U];
        }
    });
    obs::platform::BigStackThread moved = std::move(t);
    CHECK(!t.joinable());
    CHECK(moved.joinable());
    moved.join();
    CHECK(!moved.joinable());
    CHECK(touched == 3072);
}

}  // namespace

int main() {
    test_big_stack_thread();
    test_heap_and_ucrt_and_seh();
    test_native_crt();
    test_window_procedure();
    test_offline_galaxy_stats();
    test_guest_threads_and_waits();
    test_win32_fs_and_window_wgl();
    test_pe_tls_and_indirect_iat_stub();
    if (g_failures != 0) {
        std::fprintf(stderr, "m2_shims_test: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("m2_shims_test: ALL PASSED\n");
    return 0;
}
