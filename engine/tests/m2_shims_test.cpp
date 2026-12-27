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
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <random>
#include <utility>
#include <string>
#include <thread>
#include <vector>
#include <unordered_map>

#include "obs/platform/archive_reader.h"
#include "obs/platform/big_stack_thread.h"
#include "obs/platform/dir_cache.h"
#include "obs/recomp/cpu_state.h"
#include "obs/recomp/guest_arena.h"
#include "obs/recomp/guest_critical_section.h"
#include "obs/recomp/guest_heap.h"
#include "obs/recomp/native_crt.h"
#include "obs/recomp/native_archive.h"
#include "obs/recomp/native_map_walk.h"
#include "obs/recomp/native_script_get.h"
#include "obs/recomp/native_sprite_quad.h"
#include "obs/recomp/native_sprite_sort.h"
#include "obs/recomp/native_image.h"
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

    // A large block gives its memory back and is clean when it is used again.
    const auto large = heap.alloc(5U << 20U);
    std::memset(arena.guest_ptr(large), 0x5A, 5U << 20U);
    heap.free(large);
    CHECK(heap.alloc(5U << 20U) == large);
    const auto* const bytes = static_cast<const std::uint8_t*>(static_cast<const void*>(arena.guest_ptr(large)));
    CHECK(std::all_of(bytes, bytes + (5U << 20U), [](std::uint8_t v) { return v == 0U; }));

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

    // Plain numbers take a shorter way.
    arena.write<std::uint32_t>(va_list + 0U, 0x80000000U);
    arena.write<std::uint32_t>(va_list + 4U, 0xFFFFFFFFU);
    arena.write<std::uint32_t>(va_list + 8U, 0xFFFFFFFFU);
    arena.write<std::uint32_t>(va_list + 12U, 0U);
    call_import(rt, cpu, 0x00600008U, {0U, 0U, buf_va, 128U, heap.alloc_cstr("%d,%i,%u,%d%%"), 0U, va_list});
    cpu.gpr[4] += 28U;
    CHECK(arena.read_cstr(buf_va) == "-2147483648,-1,4294967295,0%");

    CHECK(ucrt.bind(0x0060000CU, "__stdio_common_vsscanf"));
    {   // An abort says where it came from: only what follows a call counts.
        CHECK(ucrt.bind(0x00600010U, "abort"));
        std::string from;
        int code = 0;
        ucrt.on_exit = [&](int c, const std::string& callers) {
            code = c;
            from = callers;
        };
        const std::uint32_t text = arena.alloc_region(0x1000U);
        arena.write<std::uint8_t>(text + 0x10U, 0xE8U);  // call rel32
        arena.write<std::uint8_t>(text + 0x20U, 0xFFU);  // call [address]
        arena.write<std::uint8_t>(text + 0x21U, 0x15U);
        const std::uint32_t before = cpu.gpr[4];
        cpu.gpr[4] -= 12U;
        arena.write<std::uint32_t>(cpu.gpr[4], text + 0x26U);
        arena.write<std::uint32_t>(cpu.gpr[4] + 4U, text + 0x40U);
        arena.write<std::uint32_t>(cpu.gpr[4] + 8U, text + 0x15U);
        call_import(rt, cpu, 0x00600010U, {});
        char want[32];
        std::snprintf(want, sizeof(want), "%x %x", text + 0x26U, text + 0x15U);
        CHECK(code == 3 && from.find(want) != std::string::npos);
        ucrt.on_exit = nullptr;
        cpu.gpr[4] = before;
    }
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
int g_wnd_destroys = 0;
std::uint32_t g_wnd_create_param = 0U;

void fake_wnd_proc(obs::recomp::CpuState* s) {
    auto* rt = static_cast<obs::recomp::Runtime*>(s->hooks->context);
    const std::uint32_t msg = rt->stack_arg32(*s, 1U);
    if (msg == 0x0001U) {  // WM_CREATE: lParam -> CREATESTRUCT, whose first field is lpCreateParams
        ++g_wnd_creates;
        g_wnd_create_param = rt->arena().read<std::uint32_t>(rt->stack_arg32(*s, 3U));
    }
    if (msg == 0x0405U) ++g_wnd_messages;
    if (msg == 0x0002U) ++g_wnd_destroys;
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
    // A window of another class is not the game's, and the game's ends only once.
    CHECK(win32.bind(0x00602010U, "USER32.dll", "CreateWindowExA"));
    CHECK(win32.bind(0x00602014U, "USER32.dll", "DestroyWindow"));
    const auto other_class = heap.alloc_cstr("STATIC");
    call_import(rt, cpu, 0x00602010U, {0U, other_class, 0U, 0U, 0U, 0U, 1U, 1U, 0U, 0U, 0U, 0U});
    const std::uint32_t hidden = cpu.gpr[0];
    CHECK(hidden != 0U && hidden != hwnd && g_wnd_creates == 1);
    for (const std::uint32_t gone : {hidden, hwnd, hwnd, hidden}) call_import(rt, cpu, 0x00602014U, {gone});
    CHECK(g_wnd_destroys == 1);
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
    // `SetEvent` and `ResetEvent` right after each other still free whoever waited.
    CHECK(win32.bind(0x00604010U, "KERNEL32.dll", "ResetEvent"));
    CHECK(win32.bind(0x00604014U, "KERNEL32.dll", "WaitForSingleObject"));
    call_import(rt, cpu, 0x00604010U, {second});
    for (const bool several : {false, true}) {
        std::thread pulse([&] {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            call_import(rt, other, 0x00604004U, {second});
            call_import(rt, other, 0x00604010U, {second});
        });
        if (several) {
            call_import(rt, cpu, 0x00604008U, {2U, handles, 0U, 5000U});
        } else {
            call_import(rt, cpu, 0x00604014U, {second, 5000U});
        }
        CHECK(cpu.gpr[0] == (several ? 1U : 0U));
        pulse.join();
    }

    // A mutex: its owner may take it again, others wait until it gave it back as often.
    CHECK(win32.bind(0x00604018U, "KERNEL32.dll", "CreateMutexA"));
    CHECK(win32.bind(0x0060401CU, "KERNEL32.dll", "ReleaseMutex"));
    call_import(rt, cpu, 0x00604018U, {0U, 1U, 0U});
    const std::uint32_t mutex = cpu.gpr[0];
    call_import(rt, cpu, 0x00604014U, {mutex, 0U});
    CHECK(cpu.gpr[0] == 0U);
    std::atomic<int> inside{0};
    std::thread rival([&] {
        call_import(rt, other, 0x00604014U, {mutex, 5U});
        CHECK(other.gpr[0] == 0x102U);
        call_import(rt, other, 0x0060401CU, {mutex});  // not its own
        CHECK(other.gpr[0] == 0U);
        call_import(rt, other, 0x00604014U, {mutex, 0xFFFFFFFFU});
        CHECK(other.gpr[0] == 0U);
        inside = 1;
        call_import(rt, other, 0x0060401CU, {mutex});
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    call_import(rt, cpu, 0x0060401CU, {mutex});
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CHECK(inside == 0);
    call_import(rt, cpu, 0x0060401CU, {mutex});
    rival.join();
    CHECK(inside == 1);
    // Whoever gives it back also wakes a wait for several things that includes it.
    call_import(rt, cpu, 0x00604014U, {mutex, 0U});
    std::thread several([&] {
        const std::uint32_t both = heap.alloc(8U, true);
        arena.write<std::uint32_t>(both, first);
        arena.write<std::uint32_t>(both + 4U, mutex);
        call_import(rt, other, 0x00604008U, {2U, both, 0U, 5000U});
        CHECK(other.gpr[0] == 1U);
        call_import(rt, other, 0x0060401CU, {mutex});
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    call_import(rt, cpu, 0x0060401CU, {mutex});
    several.join();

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

    // The copies that are kept of overwritten saves are not in the game's list.
    const auto backup_mask_va = heap.alloc_cstr("C:\\BattleBrothers\\data\\one.sav*");
    std::ofstream(tmp / "install" / "data" / "one.sav.bak1") << "old";
    call_import(rt, cpu, 0x0060100CU, {backup_mask_va, fd_va});
    CHECK(cpu.gpr[0] == 0xFFFFFFFFU);
    std::ofstream(tmp / "install" / "data" / "one.sav") << "new";
    call_import(rt, cpu, 0x0060100CU, {backup_mask_va, fd_va});
    CHECK(cpu.gpr[0] != 0xFFFFFFFFU);
    CHECK(arena.read_cstr(fd_va + 44U) == "one.sav");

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

// Both ways in which the game writes files keep the old save until the new one is complete.
void test_saves_through_the_shims() {
    const auto tmp = std::filesystem::temp_directory_path() / "openbros_m2_saves";
    std::error_code ec;
    std::filesystem::remove_all(tmp, ec);
    std::filesystem::create_directories(tmp / "docs", ec);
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
    auto win32 = std::make_unique<obs::recomp::shim::Win32Shim>(rt, heap, proc, cfg);
    obs::recomp::shim::Ucrt32Shim ucrt(rt, heap);
    ucrt.map_path = [&](const std::string& p) { return win32->map_win32_path(p); };
    ucrt.save_writes = win32->save_writes;
    int told = 0;
    win32->save_writes->on_failed = [&](const std::string&) { ++told; };

    enum : std::uint32_t { create = 0x00606000U, write = 0x00606004U, close = 0x00606008U, error = 0x0060600CU,
                           fopen_s = 0x00606010U, fwrite = 0x00606014U, fclose = 0x00606018U, tol = 0x0060601CU,
                           toul = 0x00606020U };
    CHECK(win32->bind(create, "KERNEL32.dll", "CreateFileA") && win32->bind(write, "KERNEL32.dll", "WriteFile"));
    CHECK(win32->bind(close, "KERNEL32.dll", "CloseHandle") && win32->bind(error, "KERNEL32.dll", "GetLastError"));
    CHECK(ucrt.bind(fopen_s, "fopen_s") && ucrt.bind(fwrite, "fwrite") && ucrt.bind(fclose, "fclose"));
    CHECK(ucrt.bind(tol, "strtol") && ucrt.bind(toul, "strtoul"));

    obs::recomp::CpuState cpu{};
    cpu.arena_base = arena.base_address();
    cpu.hooks = rt.hooks();
    cpu.teb = thread.teb_va;
    cpu.gpr[4] = arena.alloc_region(0x10000U) + 0x8000U;
    const auto call = [&](std::uint32_t slot, std::initializer_list<std::uint32_t> args) {
        const std::uint32_t before = cpu.gpr[4];
        call_import(rt, cpu, slot, args);
        cpu.gpr[4] = before;
        return cpu.gpr[0];
    };
    const auto name = heap.alloc_cstr("C:\\Users\\Player\\Documents\\a.sav");
    const auto count = heap.alloc(4U, true);
    const auto file = tmp / "docs" / "a.sav";
    const auto text = [](const std::filesystem::path& p) {
        std::ifstream f(p, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(f), {});
    };
    const auto begin = [&](const char* what) {
        const std::uint32_t h = call(create, {name, 0x40000000U, 0U, 0U, 2U, 0x80U, 0U});  // CREATE_ALWAYS
        CHECK(h != 0xFFFFFFFFU);
        CHECK(call(write, {h, heap.alloc_cstr(what), static_cast<std::uint32_t>(std::strlen(what)), count, 0U}) == 1U);
        return h;
    };
    CHECK(call(close, {begin("one")}) == 1U && text(file) == "one");
    const std::uint32_t half = begin("tw");
    CHECK(text(file) == "one" && call(close, {half}) == 1U && text(file) == "tw");
    CHECK(text(file.string() + ".bak1") == "one");

    // The C runtime's way.
    const auto fp = heap.alloc(4U, true);
    CHECK(call(fopen_s, {fp, name, heap.alloc_cstr("wb")}) == 0U);
    CHECK(call(fwrite, {heap.alloc_cstr("three"), 1U, 5U, arena.read<std::uint32_t>(fp)}) == 5U && text(file) == "tw");
    CHECK(call(fclose, {arena.read<std::uint32_t>(fp)}) == 0U && text(file) == "three");
    CHECK(text(file.string() + ".bak1") == "tw" && text(file.string() + ".bak2") == "one");

    // A file that is cut where the game stopped writing.
    CHECK(win32->bind(0x00606024U, "KERNEL32.dll", "SetEndOfFile"));
    const auto cfg_name = heap.alloc_cstr("C:\\Users\\Player\\Documents\\config.cfg");
    { std::ofstream(tmp / "docs" / "config.cfg") << "a long old text"; }
    const std::uint32_t open = call(create, {cfg_name, 0xC0000000U, 0U, 0U, 3U, 0x80U, 0U});
    CHECK(call(write, {open, heap.alloc_cstr("new"), 3U, count, 0U}) == 1U && call(0x00606024U, {open}) == 1U);
    CHECK(call(close, {open}) == 1U && text(tmp / "docs" / "config.cfg") == "new");

    // CREATE_NEW leaves a file alone, OPEN_EXISTING and TRUNCATE_EXISTING make none.
    CHECK(call(create, {name, 0x40000000U, 0U, 0U, 1U, 0x80U, 0U}) == 0xFFFFFFFFU && call(error, {}) == 80U);
    const auto none = heap.alloc_cstr("C:\\Users\\Player\\Documents\\none.sav");
    for (const std::uint32_t how : {3U, 5U}) {
        CHECK(call(create, {none, 0x40000000U, 0U, 0U, how, 0x80U, 0U}) == 0xFFFFFFFFU && call(error, {}) == 2U);
    }
    CHECK(!std::filesystem::exists(tmp / "docs" / "none.sav"));

#ifndef _WIN32
    // A full disk: the game is told, the player too, and the save before is still there.
    std::filesystem::create_symlink("/dev/full", file.string() + ".obs_tmp");
    const std::uint32_t full = call(create, {name, 0x40000000U, 0U, 0U, 2U, 0x80U, 0U});
    const auto big = heap.alloc(100000U, true);
    CHECK(call(write, {full, big, 100000U, count, 0U}) == 0U && call(error, {}) == 112U);
    CHECK(call(close, {full}) == 0U && told == 1 && text(file) == "three");
#endif

    // `long` has 32 bits there.
    CHECK(call(tol, {heap.alloc_cstr("99999999999"), 0U, 10U}) == 0x7FFFFFFFU);
    CHECK(call(tol, {heap.alloc_cstr("-99999999999"), 0U, 10U}) == 0x80000000U);
    CHECK(call(tol, {heap.alloc_cstr("-7x"), 0U, 10U}) == static_cast<std::uint32_t>(-7));
    CHECK(call(toul, {heap.alloc_cstr("99999999999"), 0U, 10U}) == 0xFFFFFFFFU);
    CHECK(call(toul, {heap.alloc_cstr("ffffffff"), 0U, 16U}) == 0xFFFFFFFFU);
    CHECK(call(toul, {heap.alloc_cstr("-1"), 0U, 10U}) == 0xFFFFFFFFU);

    // The game ends in the middle.
    (void)begin("fo");
    win32.reset();
    CHECK(text(file) == "three" && !std::filesystem::exists(file.string() + ".obs_tmp"));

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

void test_linked_calls() {
    obs::recomp::GuestArena arena;
    std::string err;
    CHECK(arena.init(&err));
    obs::recomp::Runtime rt(arena);
    const obs::recomp::FnRow table{0x00401000U, 0U, [](obs::recomp::CpuState* s) { s->gpr[0] = 1U; }};
    rt.add_table(&table, 1U);
    rt.register_import(0x00602000U, [](obs::recomp::CpuState& s, obs::recomp::GuestArena&) { s.gpr[0] = 7U; }, false);
    const void* cells[4] = {};
    const obs::recomp::LinkRow rows[4] = {{0x00401000U, 0U, &cells[0]}, {0x00402000U, 0U, &cells[1]},
                                          {0x00602000U, 1U, &cells[2]}, {0x00602004U, 1U, &cells[3]}};
    rt.add_links(rows, 4U);
    // A replacement made before `link` is what the cell holds.
    rt.replace(0x00401000U, [](obs::recomp::CpuState* s) { s->gpr[0] = 2U; });
    rt.link();
    obs::recomp::CpuState cpu{};
    cpu.hooks = rt.hooks();
    CHECK(cells[0] != nullptr && cells[2] != nullptr);
    CHECK(cells[1] == nullptr && cells[3] == nullptr);  // unknown addresses keep the slow way and its error
    reinterpret_cast<obs::recomp::GuestFn>(const_cast<void*>(cells[0]))(&cpu);
    CHECK(cpu.gpr[0] == 2U);
    cpu.hooks->import_linked(&cpu, cells[2]);
    CHECK(cpu.gpr[0] == 7U);
}

void test_critical_section() {
    obs::recomp::GuestArena arena;
    std::string err;
    CHECK(arena.init(&err));
    const std::uint32_t va = arena.alloc_region(0x1000U, &err);
    const obs::recomp::GuestCriticalSection cs(arena, va);
    std::memset(arena.guest_ptr(va), 0xCD, 24U);  // what a heap block may hold before the game sets it up
    cs.reset();
    const auto never = [] { return false; };

    // The owner may enter again. Other threads get in after as many leaves.
    cs.enter(never);
    CHECK(cs.try_enter());
    std::thread([&] { CHECK(!cs.try_enter()); cs.leave(); }).join();  // not the owner: no effect
    cs.leave();
    std::thread([&] { CHECK(!cs.try_enter()); }).join();
    cs.leave();
    std::thread([&] { CHECK(cs.try_enter()); cs.leave(); }).join();

    int counter = 0;
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([&] {
            for (int i = 0; i < 20000; ++i) {
                cs.enter(never);
                ++counter;
                cs.leave();
            }
        });
    }
    for (auto& t : threads) t.join();
    CHECK(counter == 80000);

    // A stopped session does not wait for an owner that is gone.
    std::thread([&] { cs.enter(never); }).join();
    std::atomic<bool> stopping{false};
    std::thread waiter([&] { cs.enter([&] { return stopping.load(); }); });
    stopping.store(true);
    waiter.join();
}

void test_archive_reader_and_dir_cache() {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "obs_m2_archive_reader";
    fs::remove_all(dir);
    fs::create_directories(dir);
    const std::string path = (dir / "Data.zip").string();
    std::string bytes(100000U, '\0');
    for (std::size_t i = 0; i < bytes.size(); ++i) bytes[i] = static_cast<char>((i * 31U + i / 257U) & 0xFFU);
    std::ofstream(path, std::ios::binary) << bytes;

    CHECK(obs::platform::SharedFile::open((dir / "none").string()) == nullptr);
    CHECK(obs::platform::SharedFile::open(dir.string()) == nullptr);
    const auto file = obs::platform::SharedFile::open(path);
    CHECK(file != nullptr);
    if (file == nullptr) return;
    // The same seeks and reads as on a stdio file, with sizes around the buffer's.
    obs::platform::ArchiveReader reader(file);
    std::FILE* ref = std::fopen(path.c_str(), "rb");
    std::vector<char> a(70000U);
    std::vector<char> b(70000U);
    std::uint32_t seed = 1U;
    const auto next = [&seed](std::uint32_t n) { return (seed = seed * 1103515245U + 12345U) / 65536U % n; };
    for (int i = 0; i < 3000; ++i) {
        const int origin = static_cast<int>(next(3U));
        const long offset = static_cast<long>(next(120000U)) - (origin == SEEK_SET ? 10000L : 60000L);
        CHECK(reader.seek(offset, origin) == (std::fseek(ref, offset, origin) == 0));
        const std::size_t n = next(4U) == 0U ? next(70000U) : next(40U);
        const std::size_t got = reader.read(a.data(), n);
        CHECK(got == std::fread(b.data(), 1U, n, ref));
        CHECK(std::memcmp(a.data(), b.data(), got) == 0);
        CHECK(reader.position() == static_cast<std::uint64_t>(std::ftell(ref)));
    }
    std::fclose(ref);

    obs::platform::DirCache cache;
    CHECK(cache.find(dir.string(), "DATA.ZIP") == "Data.zip");
    CHECK(cache.find(dir.string(), "other.txt").empty());
    CHECK(cache.find((dir / "none").string(), "x").empty());
    // A folder that settled is remembered, and a change is still seen.
    fs::last_write_time(dir, fs::file_time_type::clock::now() - std::chrono::hours(1));
    CHECK(cache.find(dir.string(), "other.txt").empty());
    CHECK(cache.find(dir.string(), "data.zip") == "Data.zip");
    std::ofstream((dir / "Other.txt").string()) << "x";
    cache.changed();
    CHECK(cache.find(dir.string(), "other.txt") == "Other.txt");
    std::ofstream((dir / "other.txt").string()) << "x";
    CHECK(cache.find(dir.string(), "other.txt") == "other.txt");
    CHECK(cache.find(dir.string(), "Other.txt") == "Other.txt");
    fs::remove((dir / "Data.zip"));
    CHECK(cache.find(dir.string(), "data.zip").empty());
    fs::remove_all(dir);
}

#if defined(OBS_HAS_ZLIB)
// A PNG of `w` x `h` with every filter type in turn, its data split into small chunks.
std::vector<std::uint8_t> make_png(std::uint32_t w, std::uint32_t h, std::uint32_t n, const std::vector<std::uint8_t>& px) {
    std::vector<std::uint8_t> raw;
    const std::size_t stride = std::size_t{w} * n;
    for (std::uint32_t y = 0; y < h; ++y) {
        const std::uint32_t type = y % 5U;
        raw.push_back(static_cast<std::uint8_t>(type));
        for (std::size_t i = 0; i < stride; ++i) {
            const auto at = [&](std::size_t back_rows, std::size_t back) {
                return y < back_rows || i < back ? 0 : int{px[(y - back_rows) * stride + i - back]};
            };
            const int a = at(0, n);
            const int b = at(1, 0);
            const int c = at(1, n);
            const int p = a + b - c;
            const int pa = std::abs(p - a);
            const int pb = std::abs(p - b);
            const int pc = std::abs(p - c);
            const int guess[5] = {0, a, b, (a + b) / 2, pa <= pb && pa <= pc ? a : (pb <= pc ? b : c)};
            raw.push_back(static_cast<std::uint8_t>(px[y * stride + i] - guess[type]));
        }
    }
    uLongf packed_size = compressBound(static_cast<uLong>(raw.size()));
    std::vector<std::uint8_t> packed(packed_size);
    CHECK(compress(packed.data(), &packed_size, raw.data(), static_cast<uLong>(raw.size())) == Z_OK);
    std::vector<std::uint8_t> out = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    const auto put32 = [&](std::vector<std::uint8_t>& v, std::uint32_t x) {
        for (int shift = 24; shift >= 0; shift -= 8) v.push_back(static_cast<std::uint8_t>(x >> shift));
    };
    const auto chunk = [&](const char* type, const std::uint8_t* data, std::size_t size) {
        put32(out, static_cast<std::uint32_t>(size));
        out.insert(out.end(), type, type + 4);
        out.insert(out.end(), data, data + size);
        put32(out, 0U);  // the CRC, which the game does not check
    };
    std::vector<std::uint8_t> header;
    put32(header, w);
    put32(header, h);
    header.insert(header.end(), {8U, static_cast<std::uint8_t>(n == 4U ? 6U : 2U), 0U, 0U, 0U});
    chunk("IHDR", header.data(), header.size());
    chunk("tEXt", header.data(), 3U);
    for (std::size_t i = 0; i < packed_size; i += 1000U) chunk("IDAT", packed.data() + i, std::min<std::size_t>(1000U, packed_size - i));
    chunk("IEND", nullptr, 0U);
    return out;
}

void test_native_png() {
    using namespace obs::recomp;
    for (const std::uint32_t n : {3U, 4U}) {
        const std::uint32_t w = 61U;
        const std::uint32_t h = 43U;
        std::vector<std::uint8_t> px(std::size_t{w} * h * n);
        for (std::size_t i = 0; i < px.size(); ++i) px[i] = static_cast<std::uint8_t>((i * i / 7U) ^ (i >> 3U));
        const std::vector<std::uint8_t> file = make_png(w, h, n, px);
        native_image::Png png;
        CHECK(native_image::parse(file.data(), file.size(), png));
        CHECK(png.width == w && png.height == h && png.channels == n);
        std::vector<std::uint8_t> out(px.size());
        CHECK(native_image::decode(png, out.data(), n));
        CHECK(out == px);
        std::vector<std::uint8_t> rgba(std::size_t{w} * h * 4U);
        CHECK(native_image::decode(png, rgba.data(), 4U));
        bool same = true;
        for (std::size_t i = 0; i < std::size_t{w} * h; ++i) {
            for (std::uint32_t k = 0; k < 4U; ++k) same = same && rgba[i * 4U + k] == (k < n ? px[i * n + k] : 255U);
        }
        CHECK(same);

        // Cut short, or damaged: never an answer, never a read past the end.
        for (std::size_t size = 0; size < file.size(); size += 97U) {
            const std::vector<std::uint8_t> cut(file.begin(), file.begin() + static_cast<std::ptrdiff_t>(size));
            CHECK(!native_image::parse(cut.data(), cut.size(), png));
        }
        std::vector<std::uint8_t> bad = file;
        bad[bad.size() / 2U] ^= 0x55U;
        if (native_image::parse(bad.data(), bad.size(), png)) CHECK(!native_image::decode(png, out.data(), n));
    }

    // In place of the game's function: handles a PNG itself and passes everything else on.
    GuestArena arena;
    std::string err;
    CHECK(arena.init(&err));
    GuestHeap heap(arena);
    Runtime rt(arena);
    CHECK(arena.commit_range(0x005C4000U, 0x1000U, &err));
    static int passed_on = 0;
    passed_on = 0;
    const FnRow row{0x005C4EA0U, 0U, [](CpuState* s) { ++passed_on; s->gpr[0] = 0U; }};
    rt.add_table(&row, 1U);
    CHECK(!native_image::install(rt, arena, heap));  // other code is there
    const std::uint8_t start[10] = {0x55, 0x8B, 0xEC, 0x81, 0xEC, 0xB8, 0x00, 0x00, 0x00, 0xA1};
    const std::uint8_t call[5] = {0xE8, 0xC9, 0xFD, 0xFF, 0xFF};
    std::memcpy(arena.guest_ptr(0x005C4EA0U), start, sizeof(start));
    std::memcpy(arena.guest_ptr(0x005C4EF2U), call, sizeof(call));
    CHECK(native_image::install(rt, arena, heap));

    const std::vector<std::uint8_t> px(12U, 9U);
    const std::vector<std::uint8_t> file = make_png(2U, 2U, 3U, px);
    const GuestAddr buffer = heap.alloc(file.size());
    std::memcpy(arena.guest_ptr(buffer), file.data(), file.size());
    const GuestAddr out = heap.alloc(12U, true);
    const GuestAddr stack = heap.alloc(4096U) + 2048U;
    CpuState cpu{};
    cpu.arena_base = arena.base_address();
    cpu.hooks = rt.hooks();
    const auto load = [&](std::uint32_t size) {
        const std::uint32_t words[7] = {0x0040DEADU, buffer, size, out, out + 4U, out + 8U, 4U};
        std::memcpy(arena.guest_ptr(stack), words, sizeof(words));
        cpu.gpr[4] = stack;
        rt.hooks()->dispatch(&cpu, 0x005C4EA0U);
        return cpu.gpr[0];
    };
    const GuestAddr pixels = load(static_cast<std::uint32_t>(file.size()));
    CHECK(pixels != 0U && passed_on == 0);
    CHECK(cpu.eip == 0x0040DEADU && cpu.gpr[4] == stack + 4U);
    CHECK(arena.read<std::uint32_t>(out) == 2U && arena.read<std::uint32_t>(out + 4U) == 2U);
    CHECK(arena.read<std::uint32_t>(out + 8U) == 4U);
    CHECK(pixels != 0U && arena.read<std::uint32_t>(pixels) == 0xFF090909U);
    CHECK(load(20U) == 0U && passed_on == 1);

    // A second time the pixels come from the storage, and only if every one of them is right.
    const auto dir = std::filesystem::temp_directory_path() / "openbros_m2_pictures";
    std::filesystem::remove_all(dir);
    PictureCache::Limits limits;
    limits.smallest = 1U;
    limits.keep_free = 0U;
    limits.most = 200U;
    const auto files = [&dir] {
        std::vector<std::filesystem::path> all;
        for (const auto& e : std::filesystem::directory_iterator(dir)) all.push_back(e.path());
        return all;
    };
    const auto load_with_cache = [&] {
        PictureCache cache(dir.string(), limits);
        native_image::use_cache(&cache);
        const GuestAddr p = load(static_cast<std::uint32_t>(file.size()));
        native_image::use_cache(nullptr);
        return p != 0U ? arena.read<std::uint32_t>(p + 12U) : 0U;
    };
    CHECK(load_with_cache() == 0xFF090909U && files().size() == 1U);
    CHECK(load_with_cache() == 0xFF090909U && files().size() == 1U);
    const auto change = [&](std::uint32_t pixel) {
        std::fstream f(files().at(0), std::ios::in | std::ios::out | std::ios::binary);
        f.seekp(24 + 12);
        f.write(reinterpret_cast<const char*>(&pixel), 4);
    };
    change(0x12345678U);  // damaged: unpacked again, and kept again
    CHECK(load_with_cache() == 0xFF090909U && files().size() == 1U);
    std::filesystem::resize_file(files().at(0), 30U);
    CHECK(load_with_cache() == 0xFF090909U && files().size() == 1U);
    {
        PictureCache cache(dir.string(), limits);
        std::vector<std::uint8_t> a(60U, 1U), c(200U, 3U), got(60U);
        cache.keep("a", a.data(), a.size());
        cache.keep("too-large", c.data(), c.size());
        CHECK(!cache.load("never", got.data(), got.size()));
    }
    {
        PictureCache cache(dir.string(), limits);
        std::vector<std::uint8_t> b(60U, 2U), got(60U), more(61U);
        CHECK(cache.load("a", got.data(), got.size()) && got[59] == 1U);
        CHECK(!cache.load("a", more.data(), more.size()));  // another size
        cache.keep("b", b.data(), b.size());
        cache.keep("c", b.data(), b.size());
    }
    std::uintmax_t bytes = 0U;
    for (const auto& f : files()) bytes += std::filesystem::file_size(f);
    CHECK(bytes <= limits.most && files().size() == 2U);  // the ones used last are still there
    // Not "c": there is room for only two of the three that this run needs.
    CHECK(std::filesystem::exists(dir / "a") && std::filesystem::exists(dir / "b") && !std::filesystem::exists(dir / "too-large"));
    {
        PictureCache cache(dir.string(), limits);
        std::vector<std::uint8_t> c(60U, 3U);
        cache.keep("c", c.data(), c.size());
    }
    CHECK(std::filesystem::exists(dir / "c") && files().size() == 2U);  // nobody needed those of the last run
    limits.keep_free = ~std::uint64_t{0U} / 2U;  // no space left: nothing new
    {
        PictureCache cache(dir.string(), limits);
        std::vector<std::uint8_t> d(8U, 4U);
        cache.keep("d", d.data(), d.size());
    }
    CHECK(files().empty());  // and the old ones make room for everything else
    std::filesystem::remove_all(dir);
}

// What the game does to a decoded picture, statement by statement.
void game_pixels(std::vector<std::uint8_t>& d, int w, int h, std::uint32_t flags) {
    const auto at = [&](int x, int y) { return d.data() + (static_cast<std::ptrdiff_t>(y) * w + x) * 4; };
    if ((flags & 0x10U) != 0U) {
        for (int y = 0; 2 * y < h; ++y) {
            for (int k = 0; k < w * 4; ++k) std::swap(at(0, y)[k], at(0, h - y - 1)[k]);
        }
    }
    for (int tx = 0; (flags & 0x02U) != 0U && tx < w / 16; ++tx) {
        for (int ty = 0; ty < h / 16; ++ty) {
            std::uint32_t sum[4] = {};
            const auto add = [&](int x0, int y0, int x1, int y1) {
                for (int y = y0; y < y1; ++y) {
                    for (int x = x0; x < x1; ++x) {
                        if (at(x, y)[3] <= 16U) continue;
                        for (int k = 0; k < 3; ++k) sum[k] += at(x, y)[k];
                        ++sum[3];
                    }
                }
            };
            const int x0 = tx * 16, y0 = ty * 16;
            int x1 = x0 + 16, y1 = y0 + 16;
            bool clear = false;
            for (int y = y0; y < y1; ++y) {
                for (int x = x0; x < x1; ++x) clear = clear || at(x, y)[3] == 0U;
            }
            if (!clear) continue;
            add(x0, y0, x1, y1);
            if (sum[3] == 0U) {
                x1 = std::min(w, x0 + 32);
                y1 = std::min(h, y0 + 32);
                add(std::max(0, x0 - 16), std::max(0, y0 - 16), x1, y1);
            }
            for (int y = y0; y < y1; ++y) {
                for (int x = x0; x < x1; ++x) {
                    if (at(x, y)[3] != 0U) continue;
                    for (int k = 0; k < 3; ++k) at(x, y)[k] = static_cast<std::uint8_t>(sum[3] != 0U ? sum[k] / sum[3] : 0U);
                }
            }
        }
    }
    for (std::size_t i = 0; (flags & 0x01U) != 0U && i < d.size(); i += 4U) {
        for (std::size_t k = 0; k < 3U; ++k) d[i + k] = static_cast<std::uint8_t>((d[i + 3U] * d[i + k] + 128U) >> 8U);
    }
}

// The search for a file in an archive, against a plain look at every name.
// The order of the numbers, whatever they begin as, and nothing lost. (That equal ones end up as in the game was
// compared with the game's own code, which is not in this repository.)
void test_sprite_sort() {
    using obs::recomp::native_sprite_sort::Sprite;
    std::uint32_t seed = 1U;
    const auto next = [&seed] { return seed = seed * 1664525U + 1013904223U; };
    for (const std::uint32_t count : {0U, 1U, 2U, 31U, 32U, 33U, 41U, 42U, 100U, 5000U}) {
        for (const std::uint32_t kinds : {1U, 3U, 40U, 1000000U}) {
            for (const int shape : {0, 1, 2}) {  // mixed, rising, falling
                std::vector<Sprite> sprites(count);
                for (std::uint32_t i = 0; i < count; ++i) {
                    const std::uint32_t value = shape == 0 ? (next() >> 8U) : shape == 1 ? i : count - i;
                    sprites[i] = {value % kinds, i};
                }
                const std::vector<Sprite> all = sprites;
                CHECK(obs::recomp::native_sprite_sort::sort(sprites.data(), sprites.data() + count, count));
                std::vector<bool> seen(count);
                for (std::uint32_t i = 0; i < count; ++i) {
                    CHECK(i == 0U || sprites[i - 1U].key >= sprites[i].key);
                    CHECK(sprites[i].at < count && !seen[sprites[i].at] && all[sprites[i].at].key == sprites[i].key);
                    if (sprites[i].at < count) seen[sprites[i].at] = true;
                }
            }
        }
    }
    std::vector<Sprite> many(100U);
    CHECK(!obs::recomp::native_sprite_sort::sort(many.data(), many.data() + many.size(), 0));
}

// One plain sprite, and which ones go to the original. (All fields of real sprites were compared with what the
// game's own code writes, which is not in this repository.)
void test_sprite_quad() {
    using namespace obs::recomp;
    namespace quad = native_sprite_quad;
    GuestArena arena;
    std::string err;
    CHECK(arena.init(&err));
    GuestHeap heap(arena);
    Runtime rt(arena);
    CHECK(arena.commit_range(0x00529000U, 0x2000U, &err));
    CHECK(arena.commit_range(0x00666000U, 0x1000U, &err));
    static int originals = 0;
    originals = 0;
    const FnRow row{quad::detail::kWriteQuad, 0U, [](CpuState* s) {
                        ++originals;
                        s->gpr[4] += 12U;
                    }};
    rt.add_table(&row, 1U);
    CHECK(!quad::install(rt, arena));  // other code is there
    CHECK(quad::install(rt, arena, quad::detail::code_hash(arena, quad::detail::kWriteQuad, quad::detail::kWriteQuadEnd)));

    const GuestAddr stack = heap.alloc(4096U, true) + 2048U;
    const GuestAddr sprite = heap.alloc(0xA0U, true), item = heap.alloc(0x40U, true), brush = heap.alloc(0x40U, true);
    const GuestAddr frames = heap.alloc(quad::detail::kFrameSize * 2U, true), textures = heap.alloc(0xC0U, true);
    const GuestAddr renderer = heap.alloc(0xE0U, true), batch = heap.alloc(0x60U, true), out = heap.alloc(1024U, true);
    arena.write<std::uint32_t>(quad::detail::kRenderer, renderer);
    arena.write<std::uint32_t>(renderer + 0xD8U, 2U);
    arena.write<std::uint32_t>(sprite, item);
    arena.write<std::uint32_t>(sprite + 4U, brush);
    arena.write<std::uint32_t>(brush + 0x34U, frames);
    arena.write<std::uint32_t>(item + 0x30U, textures);
    arena.write<std::uint32_t>(sprite + 0x68U, 1U);  // the second frame
    for (std::uint32_t i = 0; i < 8U; ++i) {
        static constexpr float kFrame[8] = {0.25F, 0.5F, 0.125F, 0.75F, -8.0F, 8.0F, -4.0F, 12.0F};
        arena.write<float>(frames + quad::detail::kFrameSize + i * 4U, kFrame[i]);
    }
    for (const std::uint32_t at : {0x30U, 0x34U, 0x38U}) arena.write<float>(sprite + at, 1.0F);
    arena.write<float>(sprite + 0x10U, 100.0F);
    arena.write<float>(sprite + 0x14U, 50.0F);
    arena.write<float>(sprite + 0x2CU, 2.0F);
    arena.write<std::uint32_t>(sprite + 0x18U, 0xFF112233U);
    CpuState cpu{};
    cpu.arena_base = arena.base_address();
    cpu.hooks = rt.hooks();
    const auto write = [&](std::uint32_t flags, std::uint32_t texture) {
        for (std::uint32_t at = 0; at < 0x54U; at += 4U) arena.write<std::uint32_t>(batch + at, at < 0x4CU ? out + at * 12U : 0U);
        arena.write<std::uint32_t>(sprite + 0x98U, flags);
        arena.write<std::uint32_t>(item + 0x10U, texture);
        arena.write<std::uint32_t>(stack + 4U, batch);
        cpu.gpr[1] = sprite;
        cpu.gpr[4] = stack;
        rt.find(quad::detail::kWriteQuad)(&cpu);
        CHECK(cpu.gpr[4] == stack + 12U);
    };
    const auto corner = [&](std::uint32_t i, float x, float y) {
        return arena.read<float>(out + i * 12U) == x && arena.read<float>(out + i * 12U + 4U) == y;
    };
    write(0U, 7U);
    CHECK(originals == 0);
    CHECK(corner(0U, 84.0F, 74.0F) && corner(1U, 84.0F, 42.0F) && corner(2U, 116.0F, 42.0F) && corner(3U, 116.0F, 74.0F));
    CHECK(arena.read<std::uint32_t>(out + 0x0CU * 12U + 12U) == 0xFF112233U);
    CHECK(arena.read<float>(out + 0x14U * 12U + 4U) == 0.75F);
    CHECK(arena.read<std::uint16_t>(out + 0x08U * 12U + 8U) == 3U);
    CHECK(arena.read<std::uint32_t>(batch + 0x4CU) == 4U && arena.read<std::uint32_t>(batch + 0x50U) == 6U);
    CHECK(arena.read<std::uint32_t>(batch) == out + 48U);
    write(1U << 10U, 9U);  // mirrored, and with another texture
    CHECK(originals == 0 && corner(0U, 116.0F, 74.0F) && arena.read<std::uint8_t>(out + 0x3CU * 12U) == 1U);
    CHECK(arena.read<std::uint32_t>(textures + 0x9CU) == 2U);
    write(0U, 11U);  // no room for a third texture
    CHECK(originals == 1);
    write(0x00100000U, 7U);  // fades into another color
    CHECK(originals == 2);
    arena.write<float>(sprite + 0x40U, 30.0F);  // turned
    write(0U, 7U);
    CHECK(originals == 3);
}

// Asking for the objects ahead must change nothing, and must not follow the pointers that the original leaves alone.
void test_map_walk() {
    using namespace obs::recomp;
    namespace walk = native_map_walk::detail;
    GuestArena arena;
    std::string err;
    CHECK(arena.init(&err));
    GuestHeap heap(arena);
    Runtime rt(arena);
    CHECK(!native_map_walk::install(rt, arena));  // the game is not there
    static int originals = 0;
    originals = 0;
    walk::g_original.store([](CpuState*) { ++originals; });

    const GuestAddr stack = heap.alloc(64U, true), view = heap.alloc(16U, true), piece = heap.alloc(0x40U, true);
    const GuestAddr end = heap.alloc(16U, true), table = heap.alloc(0x40U, true);
    arena.write<std::uint32_t>(stack + 8U, view);
    arena.write<std::uint32_t>(piece + 0x18U, end);
    arena.write<std::uint32_t>(table + 0x28U, walk::kDrawThing);
    GuestAddr before = end;
    // Drawn; hidden without a sprite; shown without a sprite; and more than the helper has room for.
    for (std::uint32_t i = 0; i < 300U; ++i) {
        const GuestAddr node = heap.alloc(16U, true), object = heap.alloc(0x40U, true);
        const GuestAddr sprite = i == 1U || i == 2U ? 0U : heap.alloc(0xA0U, true);
        arena.write<std::uint32_t>(before, node);
        arena.write<std::uint32_t>(node, end);
        arena.write<std::uint32_t>(node + 0x0CU, object);
        arena.write<std::uint32_t>(object, table);
        arena.write<std::uint32_t>(object + 0x30U, i == 1U ? 0U : 4U);
        arena.write<std::uint32_t>(object + 0x38U, sprite);
        before = node;
    }
    CpuState cpu{};
    cpu.arena_base = arena.base_address();
    cpu.gpr[1] = piece;
    cpu.gpr[4] = stack;
    const CpuState start = cpu;
    walk::draw_piece(&cpu);
    CHECK(originals == 1);
    CHECK(std::memcmp(cpu.gpr, start.gpr, sizeof(cpu.gpr)) == 0 && cpu.eip == start.eip);
    arena.write<float>(piece + 0x20U, 5.0F);  // out of view: its list is not touched
    arena.write<std::uint32_t>(piece + 0x18U, 0U);
    walk::draw_piece(&cpu);
    CHECK(originals == 2);
    walk::g_original.store(nullptr);
}

// Looking up a name must find what the game's own function finds, count the users of values as it does, and leave to it
// whatever is no table.
void test_script_get() {
    using namespace obs::recomp;
    namespace script = native_script_get::detail;
    using script::Value;
    static int originals, asked_parents, no_names, freed;
    static std::uint32_t parents_say;
    originals = asked_parents = no_names = freed = 0;
    GuestArena arena;
    std::string err;
    CHECK(arena.init(&err));
    GuestHeap heap(arena);
    Runtime rt(arena);
    CHECK(!native_script_get::install(rt, arena));  // the game is not there

    const auto leave = [](CpuState* s, std::uint32_t arguments) {
        s->eip = static_cast<Runtime*>(s->hooks->context)->arena().read<std::uint32_t>(s->gpr[4]);
        s->gpr[4] += 4U + arguments;
    };
    static const auto g_leave = leave;
    script::g_original.store([](CpuState*) { ++originals; });
    script::g_ask_parents.store([](CpuState* s) {
        ++asked_parents;
        s->gpr[0] = parents_say;
        g_leave(s, 12U);
    });
    script::g_no_such_name.store([](CpuState* s) {
        ++no_names;
        s->gpr[0] = 77U;
        g_leave(s, 4U);
    });
    constexpr GuestAddr kFree = 0x00584BB0U;
    const FnRow free_row = {kFree, 0U, [](CpuState* s) {
                                ++freed;
                                g_leave(s, 0U);
                            }};
    rt.add_table(&free_row, 1U);

    const auto put = [&](GuestAddr at, std::uint32_t v) { CHECK(arena.write<std::uint32_t>(at, v)); };
    const auto word = [&](GuestAddr at) { return arena.read<std::uint32_t>(at); };
    const GuestAddr methods = heap.alloc(32U, true);
    put(methods + 4U, kFree);
    const auto object = [&](std::uint32_t type) {
        const GuestAddr at = heap.alloc(0x40U, true);
        put(at, methods);
        put(at + 4U, 1U);
        return Value{type, at};
    };
    const auto text = [&](std::uint32_t hash) {
        const Value v = object(script::kString);
        put(v.data + 0x18U, hash);
        return v;
    };
    // Four places: with more names than that some share one.
    const auto table = [&](GuestAddr parent) {
        const Value v = object(script::kTable);
        CHECK(arena.commit_range(script::kTableMethods, 32U, &err));
        put(v.data, script::kTableMethods);
        put(v.data + 0x18U, parent);
        const GuestAddr places = heap.alloc(4U * 20U, true);
        for (std::uint32_t i = 0; i < 4U; ++i) put(places + i * 20U + 8U, script::kNull);
        put(v.data + 0x20U, places);
        put(v.data + 0x24U, 4U);
        return v.data;
    };
    const auto add = [&](GuestAddr to, Value name, std::uint32_t hash, Value value) {
        GuestAddr at = word(to + 0x20U) + (hash & 3U) * 20U;
        if (word(at + 8U) != script::kNull) {
            const GuestAddr more = heap.alloc(20U, true);
            put(more + 0x10U, word(at + 0x10U));
            put(at + 0x10U, more);
            at = more;
        }
        arena.write(at, value);
        arena.write(at + 8U, name);
    };

    const GuestAddr grandparent = table(0U), parent = table(grandparent), self_table = table(parent);
    const GuestAddr every = table(0U), root = table(0U);
    const Value own = text(5U), up = text(9U), top = text(13U), len = text(6U), global = text(21U), none = text(17U), handler = text(8U);
    const Value weak = text(33U), counted = object(0x08000040U), target = object(0x08000040U), link = object(script::kWeakReference);
    arena.write(link.data + 0x0CU, target);
    add(self_table, own, 5U, {script::kInteger, 1U});
    add(self_table, weak, 33U, link);
    add(self_table, {script::kInteger, 0xFFFFFFFFU}, 0xFFFFFFFFU, {script::kInteger, 6U});
    add(self_table, {script::kBool, 1U}, 1U, {script::kInteger, 7U});
    add(self_table, {0x08000040U, 0x9000U}, 0x9000U >> 3U, {script::kInteger, 8U});
    add(parent, own, 5U, {script::kInteger, 2U});
    add(parent, up, 9U, counted);
    add(grandparent, top, 13U, {script::kInteger, 3U});
    add(every, len, 6U, {script::kInteger, 4U});
    add(root, global, 21U, {script::kInteger, 5U});

    const GuestAddr vm = heap.alloc(0x100U, true), shared = heap.alloc(0x100U, true), list = heap.alloc(16U, true);
    const GuestAddr names = heap.alloc(0x80U, true);
    put(vm + 0x8CU, shared);
    put(vm + 0x34U, root);
    put(shared, list);
    put(shared + 0x54U, every);
    put(list, names);
    arena.write(names + 7U * 8U, handler);

    const GuestAddr stack = heap.alloc(4096U, true) + 2048U, self = heap.alloc(8U), key = heap.alloc(8U), to = heap.alloc(8U);
    CpuState cpu{};
    cpu.arena_base = arena.base_address();
    cpu.hooks = rt.hooks();
    const auto get = [&](Value name, std::uint32_t self_index = 0U, std::uint32_t raw = 0U, Value object_type = {}, std::uint32_t back = 0x0058CACEU) {
        arena.write(self, object_type.type != 0U ? object_type : Value{script::kTable, self_table});
        arena.write(key, name);
        const std::uint32_t words[6] = {back, self, key, to, raw, self_index};
        for (std::uint32_t i = 0; i < 6U; ++i) put(stack + i * 4U, words[i]);
        for (std::uint32_t i = 0; i < 8U; ++i) cpu.gpr[i] = 0x100U + i;
        cpu.gpr[1] = vm;
        cpu.gpr[4] = stack;
        const int before = originals;
        script::get(&cpu);
        CHECK(cpu.gpr[3] == 0x103U && cpu.gpr[5] == 0x105U && cpu.gpr[6] == 0x106U && cpu.gpr[7] == 0x107U);
        if (originals != before) return 2;
        CHECK(cpu.gpr[4] == stack + 0x18U && cpu.eip == back);
        return static_cast<int>(cpu.gpr[0] & 0xFFU);
    };
    const auto holds = [&](Value v) {
        const Value got = arena.read<Value>(to);
        return got.type == v.type && got.data == v.data;
    };
    arena.write(to, Value{script::kNull, 0U});
    CHECK(get(own) == 1 && holds({script::kInteger, 1U}));  // not its parent's
    CHECK(get(up) == 1 && holds(counted) && word(counted.data + 4U) == 2U);
    CHECK(get(weak) == 1 && holds(target) && word(target.data + 4U) == 2U && word(counted.data + 4U) == 1U);
    CHECK(get(top, 5U) == 1 && holds({script::kInteger, 3U}) && word(target.data + 4U) == 1U);
    CHECK(get(len, 5U) == 1 && holds({script::kInteger, 4U}));
    CHECK(get(global) == 1 && holds({script::kInteger, 5U}));
    CHECK(get({script::kInteger, 0xFFFFFFFFU}) == 1 && holds({script::kInteger, 6U}));
    CHECK(get({script::kBool, 1U}) == 1 && holds({script::kInteger, 7U}));
    CHECK(get({0x08000040U, 0x9000U}) == 1 && holds({script::kInteger, 8U}));
    CHECK(get({script::kInteger, 1U}, 5U) == 0);  // the same number and place as `true`, but another type
    CHECK(no_names == 1 && freed == 0 && holds({script::kInteger, 8U}));
    CHECK(get(global, 5U) == 0 && no_names == 2);
    CHECK(get(none) == 0 && no_names == 3);
    CHECK(get(none, 666U, 0U, {}, 0x0058F4B6U) == 0 && no_names == 4);  // also for a parent that is asked

    // The value that lay there goes with its last user.
    put(target.data + 4U, 1U);
    arena.write(to, target);
    CHECK(get(own) == 1 && freed == 1 && word(target.data + 4U) == 0U && holds({script::kInteger, 1U}));

    // Left to the original.
    CHECK(get(own, 0U, 1U) == 2);
    CHECK(get(own, 0U, 0U, {0x0A008000U, self_table}) == 2);
    CHECK(get({script::kFloat, 0x3F800000U}) == 2 && get({script::kNull, 0U}) == 2);
    CHECK(asked_parents == 0);

    // A handler: only asked when no table has the name, and what it says counts.
    add(grandparent, handler, 8U, {0x08000100U, 0x9000U});
    CHECK(get(top) == 1 && asked_parents == 0);
    parents_say = 0U;
    CHECK(get(none) == 1 && asked_parents == 1);
    parents_say = 2U;
    CHECK(get(none) == 0 && asked_parents == 2 && no_names == 4);
    parents_say = 1U;
    CHECK(get(none) == 0 && asked_parents == 3 && no_names == 5);
    CHECK(get(len) == 1 && asked_parents == 4 && holds({script::kInteger, 4U}));
    // A handler of the table that was asked itself is not for it.
    CHECK(get(none, 0U, 0U, {script::kTable, grandparent}) == 0 && asked_parents == 4 && no_names == 6);

    rt.request_stop();  // control goes elsewhere: no more is done
    script::g_ask_parents.store([](CpuState* s) { s->eip = Runtime::kFaultEip; });
    const int before = no_names;
    arena.write(self, Value{script::kTable, self_table});
    cpu.gpr[1] = vm;
    cpu.gpr[4] = stack;
    script::get(&cpu);
    CHECK(cpu.eip == Runtime::kFaultEip && no_names == before);
    script::g_original.store(nullptr);
    script::g_ask_parents.store(nullptr);
    script::g_no_such_name.store(nullptr);
}

void test_archive_search() {
    using namespace obs::recomp;
    GuestArena arena;
    std::string err;
    CHECK(arena.init(&err));
    GuestHeap heap(arena);
    Runtime rt(arena);
    CHECK(arena.commit_range(0x00428000U, 0x7000U, &err));
    static std::uint32_t errors = 0U;
    static std::uint32_t error_text = 0U;
    static bool stops = false;
    errors = 0U;
    const FnRow rows[2] = {{0x004280C0U, 0U,
                            [](CpuState* s) {
                                ++errors;
                                const char* const top = reinterpret_cast<const char*>(static_cast<std::uintptr_t>(s->arena_base)) + s->gpr[4];
                                std::memcpy(&error_text, top + 4U, 4U);
                                if (stops) {  // the game is ending: control does not come back here
                                    s->eip = Runtime::kFaultEip;
                                    return;
                                }
                                std::memcpy(&s->eip, top, 4U);
                                s->gpr[0] = 77U;
                                s->gpr[4] += 4U;
                            }},
                           {0x0042EBF0U, 0U, [](CpuState*) {}}};
    rt.add_table(rows, 2U);
    CHECK(!native_archive::install(rt, arena));  // other code is there
    const std::uint8_t start[21] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x0C, 0x8B, 0x42, 0x08, 0x53, 0x56,
                                    0x89, 0x45, 0xF4, 0x8B, 0x45, 0x08, 0x57, 0x8D, 0x70, 0x01};
    const std::uint8_t error[10] = {0x68, 0x28, 0x2D, 0x61, 0x00, 0xE8, 0x8C, 0x94, 0xFF, 0xFF};
    const std::uint8_t entry_code[11] = {0x8D, 0x04, 0x76, 0x5F, 0xC1, 0xE0, 0x04, 0x03, 0x45, 0xF4, 0x5E};
    std::memcpy(arena.guest_ptr(0x0042EBF0U), start, sizeof(start));
    std::memcpy(arena.guest_ptr(0x0042EC2AU), error, sizeof(error));
    std::memcpy(arena.guest_ptr(0x0042ECB1U), entry_code, sizeof(entry_code));
    CHECK(native_archive::install(rt, arena));

    std::vector<std::string> names;
    for (const char* folder : {"brushes/", "gfx/", "gfx/ui/", "scripts/ai/", "scripts/ai-old/", "sounds/"}) {
        for (int i = 0; i < 40; ++i) names.push_back(std::string(folder) + "file_" + std::to_string(i * 7) + ".cnut");
    }
    names.emplace_back("readme");
    names.emplace_back("readme.txt");
    std::sort(names.begin(), names.end());
    const GuestAddr stack = heap.alloc(4096U) + 2048U;
    const GuestAddr info = heap.alloc(32U, true);
    const GuestAddr path = heap.alloc(256U);
    const GuestAddr folder = heap.alloc(4U);
    CpuState cpu{};
    cpu.arena_base = arena.base_address();
    cpu.hooks = rt.hooks();
    for (const std::size_t count : {std::size_t{0}, std::size_t{1}, std::size_t{2}, names.size()}) {
        const GuestAddr entries = heap.alloc(count * 48U + 48U, true);
        for (std::size_t i = 0; i < count; ++i) {
            const GuestAddr name = heap.alloc(names[i].size() + 1U);
            std::memcpy(arena.guest_ptr(name), names[i].c_str(), names[i].size() + 1U);
            std::memcpy(arena.guest_ptr(entries + static_cast<std::uint32_t>(i) * 48U), &name, 4U);
        }
        const std::uint32_t about[3] = {0U, 0xABCD0000U | static_cast<std::uint32_t>(count), entries};
        std::memcpy(arena.guest_ptr(info), about, sizeof(about));
        std::vector<std::string> asked = names;
        for (const char* more : {"gfx", "gfx/ui", "scripts", "scripts/ai", "scripts/a", "read", "zzz", "a", "gfx/ui/file_7.cnut.x"}) {
            asked.emplace_back(more);
        }
        for (const std::string& what : asked) {
            for (const bool ask_folder : {true, false}) {
                std::uint32_t expected = 0U;
                std::uint32_t is_folder = 0U;
                for (std::size_t i = 0; i < count; ++i) {
                    if (names[i] == what) expected = entries + static_cast<std::uint32_t>(i) * 48U;
                    if (names[i].compare(0U, what.size() + 1U, what + "/") == 0) is_folder = 1U;
                }
                std::memcpy(arena.guest_ptr(path), what.c_str(), what.size() + 1U);
                std::memset(arena.guest_ptr(folder), 0xEE, 4U);
                const std::uint32_t words[3] = {0x0040DEADU, path, ask_folder ? folder : 0U};
                std::memcpy(arena.guest_ptr(stack), words, sizeof(words));
                cpu.gpr[4] = stack;
                cpu.gpr[2] = info;
                errors = 0U;
                rt.hooks()->dispatch(&cpu, 0x0042EBF0U);
                std::uint32_t told = 0U;
                std::memcpy(&told, arena.guest_ptr(folder), 4U);
                CHECK(cpu.gpr[0] == expected);
                CHECK(cpu.gpr[4] == stack + 4U && cpu.eip == 0x0040DEADU);
                CHECK(told == (ask_folder ? is_folder : 0xEEEEEEEEU));
                CHECK(errors == (expected != 0U || (ask_folder && is_folder != 0U) ? 0U : 1U));
                if (errors != 0U) CHECK(error_text == 0x00612D28U);
            }
        }
    }
    // The game ends while it notes the error: control must stay where that put it.
    const std::uint32_t words[3] = {0x0040DEADU, path, 0U};
    std::memcpy(arena.guest_ptr(path), "none", 5U);
    std::memcpy(arena.guest_ptr(stack), words, sizeof(words));
    cpu.gpr[4] = stack;
    cpu.gpr[2] = info;
    stops = true;
    rt.hooks()->dispatch(&cpu, 0x0042EBF0U);
    CHECK(cpu.eip == Runtime::kFaultEip);
}

void test_picture_pixels() {
    std::mt19937 rng(7U);
    for (int round = 0; round < 200; ++round) {
        const int w = 1 + static_cast<int>(rng() % 90U), h = 1 + static_cast<int>(rng() % 90U);
        std::vector<std::uint8_t> a(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4U);
        for (auto& v : a) v = static_cast<std::uint8_t>(rng());
        for (int k = 0; k < 6; ++k) {  // areas that are solid, clear or nearly clear
            const int x0 = static_cast<int>(rng() % 90U), y0 = static_cast<int>(rng() % 90U), size = static_cast<int>(rng() % 60U);
            const auto alpha = static_cast<std::uint8_t>(k % 3 == 0 ? 255U : k % 3 == 1 ? 0U : rng() % 18U);
            for (int y = y0; y < std::min(h, y0 + size); ++y) {
                for (int x = x0; x < std::min(w, x0 + size); ++x) a[static_cast<std::size_t>((y * w + x) * 4 + 3)] = alpha;
            }
        }
        std::vector<std::uint32_t> b(a.size() / 4U);
        std::memcpy(b.data(), a.data(), a.size());
        const std::uint32_t flags = rng() & 0x13U;
        game_pixels(a, w, h, flags);
        obs::recomp::native_image::prepare_pixels(b.data(), static_cast<std::uint32_t>(w), static_cast<std::uint32_t>(h), flags);
        CHECK(std::memcmp(a.data(), b.data(), a.size()) == 0);
    }
}
#endif

}  // namespace

int main() {
#if defined(OBS_HAS_ZLIB)
    test_native_png();
    test_archive_search();
    test_sprite_sort();
    test_sprite_quad();
    test_map_walk();
    test_script_get();
    test_picture_pixels();
#endif
    test_critical_section();
    test_linked_calls();
    test_archive_reader_and_dir_cache();
    test_big_stack_thread();
    test_heap_and_ucrt_and_seh();
    test_native_crt();
    test_window_procedure();
    test_offline_galaxy_stats();
    test_guest_threads_and_waits();
    test_win32_fs_and_window_wgl();
    test_saves_through_the_shims();
    test_pe_tls_and_indirect_iat_stub();
    if (g_failures != 0) {
        std::fprintf(stderr, "m2_shims_test: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("m2_shims_test: ALL PASSED\n");
    return 0;
}
