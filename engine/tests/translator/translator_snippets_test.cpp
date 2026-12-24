// Runs every snippet of make_snippets.py twice with the same registers and memory: on the processor itself, in
// 32-bit mode, and translated. Everything that x86 defines has to come out the same.
//
//   translator_snippets_test <folder of the snippets> <runs of each> <"game" or "strict">
//
// Only for x86-64 Linux. "game" translates like tools/m2_headless_boot, "strict" without its shortcuts.

#include <immintrin.h>
#include <setjmp.h>
#include <signal.h>
#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "code_loader.h"
#include "discover32.h"
#include "lift32.h"
#include "obs/recomp/cpu_state.h"
#include "obs/recomp/guest_arena.h"
#include "obs/recomp/runtime.h"

using namespace obs::recomp;

namespace {

using u8 = std::uint8_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;

// All below 4 GiB, so that both kinds of code use the same addresses.
constexpr u32 kCode = 0x20000000U;
constexpr u32 kData = 0x21000000U;
constexpr u32 kStack = 0x22000000U;
constexpr u32 kControl = 0x23000000U;  // the switch to 32-bit mode and back; rsp is kept at +0x2000
constexpr u32 kSwitchStack = kControl + 0x1800U;
constexpr u32 kTarget = kControl + 0x7000U;
constexpr u32 kStub = kControl + 0x8000U;
constexpr u32 kWayBack = kControl + 0x9000U;
constexpr std::size_t kBlock = 4096U;
constexpr std::size_t kXmm = 160U;  // place in an fxsave picture

struct Registers {
    u32 gpr[8];
    u32 flags;
    u32 unused[7];
    alignas(16) u8 fx[512];
};
struct Control {
    Registers in, out;
};

template <class T>
T* at(u32 address) {
    return reinterpret_cast<T*>(static_cast<std::uintptr_t>(address));
}
template <class T>
T read(const u8* p) {
    T v;
    std::memcpy(&v, p, sizeof v);
    return v;
}

struct Snippet {
    std::string name, marks, text;
    u32 va = 0U;
    bool marked(char c) const { return marks.find(c) != std::string::npos; }
};

sigjmp_buf g_after_fault;
volatile sig_atomic_t g_fault = 0;

void on_signal(int number) {
    g_fault = number;
    siglongjmp(g_after_fault, 1);
}

}  // namespace

extern "C" void obs_test_go32(u32 stub);
extern "C" void obs_test_back64();
asm(R"(
.globl obs_test_go32
obs_test_go32:
    push %rbx
    push %rbp
    push %r12
    push %r13
    push %r14
    push %r15
    mov $0x23002000, %eax
    mov %rsp, (%rax)
    mov $0x2b, %ecx
    mov %ecx, %ds
    mov %ecx, %es
    mov $0x23001800, %esp
    push $0x23
    push %rdi
    lretq
.globl obs_test_back64
obs_test_back64:
    mov $0x23002000, %eax
    mov (%rax), %rsp
    cld
    pop %r15
    pop %r14
    pop %r13
    pop %r12
    pop %rbp
    pop %rbx
    ret
)");

namespace {

// 32-bit code that loads `in`, calls the snippet and stores `out`. Returns where the snippet returns to.
u32 write_stub() {
    u8* const start = at<u8>(kStub);
    u8* p = start;
    const auto bytes = [&](std::initializer_list<int> list) {
        for (const int b : list) *p++ = static_cast<u8>(b);
    };
    const auto dword = [&](u32 v) {
        std::memcpy(p, &v, 4U);
        p += 4;
    };
    const u32 in = kControl + static_cast<u32>(offsetof(Control, in));
    const u32 out = kControl + static_cast<u32>(offsetof(Control, out));
    const u32 flags = static_cast<u32>(offsetof(Registers, flags));
    const u32 fx = static_cast<u32>(offsetof(Registers, fx));
    bytes({0x0F, 0xAE, 0x0D}), dword(in + fx);  // fxrstor
    bytes({0xFF, 0x35}), dword(in + flags), bytes({0x9D});  // push; popfd
    bytes({0x8B, 0x25}), dword(in + 16U);
    for (int r = 0; r < 8; ++r) {
        if (r != 4) bytes({0x8B, 0x05 | (r << 3)}), dword(in + 4U * static_cast<u32>(r));
    }
    bytes({0xFF, 0x15}), dword(kTarget);
    const u32 return_va = kStub + static_cast<u32>(p - start);
    for (int r = 0; r < 8; ++r) bytes({0x89, 0x05 | (r << 3)}), dword(out + 4U * static_cast<u32>(r));
    bytes({0xBC}), dword(kSwitchStack), bytes({0x9C, 0x8F, 0x05}), dword(out + flags);  // pushfd; pop
    bytes({0xFC, 0x0F, 0xAE, 0x05}), dword(out + fx), bytes({0xDB, 0xE3});              // cld; fxsave; fninit
    bytes({0xEA}), dword(kWayBack), bytes({0x33, 0x00});                                // to 64-bit code
    u8* back = at<u8>(kWayBack);
    const auto target = reinterpret_cast<std::uintptr_t>(&obs_test_back64);
    back[0] = 0x48U, back[1] = 0xB8U;  // mov rax, target; jmp rax
    std::memcpy(back + 2, &target, 8U);
    back[10] = 0xFFU, back[11] = 0xE0U;
    return return_va;
}

// Numbers with many zeros, ones, borders of the types, infinities and NaNs among them.
class Values {
public:
    explicit Values(u64 seed) : random_(seed) {}
    u64 any() { return random_(); }
    u64 below(u64 n) { return random_() % n; }

    u32 integer() {
        static constexpr std::array<u32, 29> kSpecial = {
            0, 1, 2, 0xFFFFFFFF, 0x7FFFFFFF, 0x80000000, 0x80000001, 0x7F, 0x80, 0xFF, 0x100, 0x7FFF, 0x8000, 0xFFFF,
            0x10000, 31, 32, 33, 8, 16, 15, 7, 9, 17, 63, 64, 24, 0xFFFFFFFE, 0x80000000};
        switch (below(4)) {
            case 0: return static_cast<u32>(any());
            case 1: return static_cast<u32>(static_cast<int>(below(513)) - 256);
            default: return kSpecial[below(kSpecial.size())];
        }
    }

    void fill(u8* out, int blocks) {
        static constexpr std::array<u32, 30> kFloats = {
            0, 0x80000000, 0x3F800000, 0xBF800000, 0x3F000000, 0xBF000000, 0x3FC00000, 0x40200000, 0x7F800000,
            0xFF800000, 0x7FC00000, 0xFFC00000, 0x7FC12345, 0x7F812345, 0x4F000000, 0xCF000000, 0x4EFFFFFF, 0x4F800000,
            0xCF000001, 0x00000001, 0x80000001, 0x00800000, 0x7F7FFFFF, 0x33800000, 0x3F7FFFFF, 0xC0200000, 0x4B000001,
            0x46FFFE00, 0x47000000, 0x41200000};
        static constexpr std::array<u64, 35> kDoubles = {
            0, 1ULL << 63U, 0x3FF0000000000000, 0xBFF0000000000000, 0x3FE0000000000000, 0xBFE0000000000000,
            0x3FF8000000000000, 0x4004000000000000, 0x7FF0000000000000, 0xFFF0000000000000, 0x7FF8000000000000,
            0xFFF8000000000000, 0x7FF8000012345678, 0x7FF0000012345678, 0x41E0000000000000, 0xC1E0000000000000,
            0x41DFFFFFFFC00000, 0x41DFFFFFFFE00000, 0xC1E0000000100000, 0xC1E0000000200000, 0x43E0000000000000,
            0xC3E0000000000000, 0x43DFFFFFFFFFFFFF, 1, 0x0010000000000000, 0x7FEFFFFFFFFFFFFF, 0x47EFFFFFE0000000,
            0x47EFFFFFF0000000, 0x36A0000000000000, 0x3690000000000000, 0x40DFFFE000000000, 0xC0E0000000000000,
            0x3810000000000000, 0x380FFFFFFFFFFFFF, 0x4059000000000000};
        for (int i = 0; i < blocks; ++i, out += 16) {
            const u64 kind = below(6);
            if (kind < 4) {
                for (int j = 0; j < 4; ++j) {
                    u32 x = kind == 0 ? integer() : kind == 3 ? static_cast<u32>(any()) : kFloats[below(kFloats.size())];
                    if (kind == 2 && below(2) != 0) {
                        const float f = static_cast<float>(static_cast<int>(below(2000000)) - 1000000) /
                                        static_cast<float>(1 + below(997));
                        std::memcpy(&x, &f, 4U);
                    }
                    std::memcpy(out + 4 * j, &x, 4U);
                }
            } else {
                for (int j = 0; j < 2; ++j) {
                    u64 x = kDoubles[below(kDoubles.size())];
                    if (below(2) != 0) {
                        const double d = static_cast<double>(static_cast<std::int64_t>(any())) /
                                         static_cast<double>(1ULL << below(64));
                        std::memcpy(&x, &d, 8U);
                    }
                    std::memcpy(out + 8 * j, &x, 8U);
                }
            }
        }
    }

private:
    std::mt19937_64 random_;
};

std::vector<Snippet> read_snippets(const std::string& path) {
    std::vector<Snippet> out;
    std::ifstream in(path);
    for (std::string line; std::getline(in, line);) {
        std::stringstream parts(line);
        std::string va;
        Snippet s;
        std::getline(parts, va, '|');
        std::getline(parts, s.name, '|');
        std::getline(parts, s.marks, '|');
        std::getline(parts, s.text);
        s.va = kCode + static_cast<u32>(std::strtoul(va.c_str(), nullptr, 16));
        out.push_back(s);
    }
    return out;
}

class Differences {
public:
    void add(const char* what, u64 expected, u64 got) {
        char line[120];
        std::snprintf(line, sizeof line, " %s: %llx, not %llx;", what, static_cast<unsigned long long>(expected),
                      static_cast<unsigned long long>(got));
        text += line;
    }
    void memory(const char* what, const u8* expected, const u8* got, std::size_t from) {
        for (std::size_t i = from; i < kBlock; i += 4U) {
            if (std::memcmp(expected + i, got + i, 4U) == 0) continue;
            add(what, read<u32>(expected + i), read<u32>(got + i));
            return;
        }
    }
    std::string text;
};

bool nan32(u32 v) { return (v & 0x7FFFFFFFU) > 0x7F800000U; }
bool nan64(u64 v) { return (v & ~(1ULL << 63U)) > 0x7FF0000000000000ULL; }
// Both the same, or two NaNs that differ in their sign or their payload, as one double or as two floats.
bool same_number(u64 a, u64 b) {
    const auto same32 = [](u32 x, u32 y) { return x == y || (nan32(x) && nan32(y)); };
    return a == b || (nan64(a) && nan64(b)) ||
           (same32(static_cast<u32>(a), static_cast<u32>(b)) && same32(static_cast<u32>(a >> 32U), static_cast<u32>(b >> 32U)));
}

// `any_nan`: `fast_nan` gives up which NaN comes out.
void compare(const Snippet& s, const Registers& cpu, const CpuState& ours, bool any_nan, Differences& out) {
    static constexpr const char* kNames[] = {"eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi"};
    for (int i = 0; i < 8; ++i) {
        if (cpu.gpr[i] != ours.gpr[i]) out.add(kNames[i], cpu.gpr[i], ours.gpr[i]);
    }
    const auto flag = [&](char name, unsigned bit, bool got) {
        const bool expected = ((cpu.flags >> bit) & 1U) != 0U;
        const char text[] = {name, 'F', 0};
        if (!s.marked(name) && expected != got) out.add(text, expected, got);
    };
    flag('C', 0, ours.cf != 0), flag('P', 2, ours.pf != 0), flag('A', 4, ours.af != 0), flag('Z', 6, ours.zf != 0);
    flag('S', 7, ours.sf != 0), flag('O', 11, ours.of != 0), flag('D', 10, ours.df != 0);
    for (int i = 0; i < 8 && !s.marked('x'); ++i) {
        const u8* a = cpu.fx + kXmm + 16 * i;
        const u8* b = reinterpret_cast<const u8*>(ours.xmm[i]);
        const std::string name = "xmm" + std::to_string(i);
        for (int half = 0; half < 2; ++half) {
            const u64 expected = read<u64>(a + 8 * half), got = read<u64>(b + 8 * half);
            if (expected == got || (any_nan && same_number(expected, got))) continue;
            out.add((name + (half != 0 ? " high" : " low")).c_str(), expected, got);
        }
    }
    const u32 top = (cpu.fx[3] >> 3U) & 7U;
    if (top != ours.fpu_top) {
        out.add("x87 top", top, ours.fpu_top);
    } else {
        for (u32 i = 0; i < 8U; ++i) {
            if (((cpu.fx[4] >> ((top + i) & 7U)) & 1U) == 0U) continue;  // empty
            long double wide = 0.0L;
            std::memcpy(&wide, cpu.fx + 32U + 16U * i, 10U);
            const double expected = static_cast<double>(wide);
            const double got = ours.fpu_st[(top + i) & 7U];
            if (std::isnan(expected) && std::isnan(got)) continue;
            u64 a = 0U, b = 0U;
            std::memcpy(&a, &expected, 8U);
            std::memcpy(&b, &got, 8U);
            if (a != b) out.add(("st" + std::to_string(i)).c_str(), a, b);
        }
    }
    const u32 status = (static_cast<u32>(ours.fpu_sw) >> 8U) & 0x45U;
    if ((cpu.fx[3] & 0x45U) != status) out.add("x87 status", cpu.fx[3] & 0x45U, status);
    if (read<std::uint16_t>(cpu.fx) != ours.fpu_cw) out.add("x87 control", read<std::uint16_t>(cpu.fx), ours.fpu_cw);
    if (((read<u32>(cpu.fx + 24) ^ ours.mxcsr) & 0xFFC0U) != 0U) out.add("mxcsr", read<u32>(cpu.fx + 24), ours.mxcsr);
}

// `longjmp` arrives behind the call of `_setjmp3`, so that place needs an entry of its own. No other call does.
bool longjmp_can_arrive() {
    constexpr u32 kBase = 0x00400000U;
    std::vector<u8> image(0x3000U, 0xCCU);
    const auto code = [&image](std::size_t at, std::initializer_list<int> bytes) {
        for (const int b : bytes) image[at++] = static_cast<u8>(b);
    };
    code(0x1000U, {0xE8, 0x1B, 0, 0, 0,                   // call 0x401020
                   0xFF, 0x15, 0x00, 0x20, 0x40, 0x00,    // call [_setjmp3]
                   0xFF, 0x15, 0x04, 0x20, 0x40, 0x00,    // call [other]
                   0xC3});
    code(0x1020U, {0xFF, 0x25, 0x00, 0x20, 0x40, 0x00});  // jmp [_setjmp3]
    Pe32Image img{};
    img.entry_rva = 0x1000U;
    img.sections.push_back({".text", 0x1000U, 0x1000U, 0x1000U, 0x1000U, 0x60000020U});
    for (const u32 slot : {0x2000U, 0x2004U}) {
        Pe32ImportEntry import{};
        import.dll = "msvcr.dll";
        import.name = slot == 0x2000U ? "_setjmp3" : "other";
        import.iat_rva = slot;
        img.imports.push_back(import);
    }
    const auto [lo, hi] = text_range32(img, kBase);
    const ImageView32 view(image.data(), kBase, image.size(), lo, hi);
    std::set<u32> interior;
    collect_function_entries32(view, img, kBase, &interior);
    return interior.count(kBase + 0x1005U) != 0U && interior.count(kBase + 0x100BU) != 0U &&
           interior.count(kBase + 0x1011U) == 0U;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 4) return 2;
    const std::string folder = argv[1];
    const int runs = std::atoi(argv[2]);
    const bool like_game = std::strcmp(argv[3], "game") == 0;

    for (const u32 base : {kCode, kData, kStack, kControl}) {
        void* const wanted = at<void>(base);
        if (::mmap(wanted, 1U << 20U, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_FIXED | MAP_PRIVATE | MAP_ANONYMOUS, -1,
                   0) != wanted) {
            std::perror("mmap");
            return 1;
        }
    }
    std::ifstream file(folder + "/snippets.bin", std::ios::binary);
    std::vector<u8> code((std::istreambuf_iterator<char>(file)), {});
    const std::vector<Snippet> snippets = read_snippets(folder + "/snippets.txt");
    if (code.empty() || snippets.size() < 1000U) {
        std::fprintf(stderr, "No snippets in %s\n", folder.c_str());
        return 1;
    }
    std::memcpy(at<u8>(kCode), code.data(), code.size());
    code.resize(code.size() + 64U, 0xCCU);

    // Translate
    int failures = 0;
    if (!longjmp_can_arrive()) {
        std::fprintf(stderr, "longjmp has no place to arrive\n");
        ++failures;
    }
    ImageView32 view(code.data(), kCode, code.size(), kCode, kCode + static_cast<u32>(code.size()));
    ImageInfo32 info{};
    info.base = kCode;
    info.fast_nan = like_game;
    if (like_game) info.single_thread.emplace_back(kCode, kCode + (1U << 20U));
    Pe32Translator translator(info);
    Discoverer32 discoverer(view);
    std::set<u32> entries;
    std::vector<u32> entry_list;
    for (const Snippet& s : snippets) {
        entries.insert(s.va);
        entry_list.push_back(s.va);
    }
    translator.declare(entry_list);
    for (const Snippet& s : snippets) {
        std::string why;
        if (translator.lift(discoverer.discover(s.va, entries), &why)) continue;
        std::printf("NOT TRANSLATED %s [%s]: %s\n", s.name.c_str(), s.text.c_str(), why.c_str());
        ++failures;
    }
    std::vector<char> object;
    std::string error;
    const std::string stem = folder + "/snippets_" + argv[3];
    if (!translator.emit_object(1, object, nullptr, &error)) {
        std::fprintf(stderr, "%s\n", error.c_str());
        return 1;
    }
    std::ofstream(stem + ".o", std::ios::binary).write(object.data(), static_cast<std::streamsize>(object.size()));
    LoadedCode loaded;
    if (!link_shared_object({stem + ".o"}, stem + ".so", &error) || !loaded.load_file(stem + ".so", &error)) {
        std::fprintf(stderr, "%s\n", error.c_str());
        return 1;
    }
    static GuestArena arena;
    if (!arena.init(&error)) {
        std::fprintf(stderr, "%s\n", error.c_str());
        return 1;
    }
    Runtime runtime(arena);
    runtime.add_table(static_cast<const FnRow*>(loaded.symbol("obs_fn_table")),
                      *static_cast<const u64*>(loaded.symbol("obs_fn_table_count")));
    std::string stopped;
    runtime.on_fault = [&](const Fault& f) { stopped = std::string(fault_name(f.kind)) + " " + f.what; };

    const u32 return_va = write_stub();
    static u8 signal_stack[65536];
    stack_t alternative{};
    alternative.ss_sp = signal_stack;
    alternative.ss_size = sizeof signal_stack;
    ::sigaltstack(&alternative, nullptr);
    struct sigaction action {};
    action.sa_handler = on_signal;
    action.sa_flags = SA_ONSTACK | SA_NODEFER;
    for (const int number : {SIGFPE, SIGSEGV, SIGILL, SIGBUS, SIGTRAP, SIGALRM}) ::sigaction(number, &action, nullptr);

    Values values(like_game ? 1U : 2U);
    Control* const control = at<Control>(kControl);
    u8* const data = at<u8>(kData);
    u8* const stack = at<u8>(kStack);
    std::vector<u8> data_before(kBlock), stack_before(kBlock), data_cpu(kBlock), stack_cpu(kBlock);
    int tested = 0;
    for (const Snippet& s : snippets) {
        if (s.marked('!') || runtime.find(s.va) == nullptr) continue;
        ++tested;
        int wrong = 0;
        std::string first;
        for (int run = 0; run < runs; ++run) {
            values.fill(data_before.data(), static_cast<int>(kBlock / 16U));
            for (u8& b : stack_before) b = static_cast<u8>(values.any());
            static Registers in;
            in = Registers{};
            for (u32& r : in.gpr) r = values.integer();
            const u32 step = s.marked('U') ? 1U : 16U;
            in.gpr[4] = kStack + 0x800U;
            in.gpr[6] = kData + 0x400U + static_cast<u32>(values.below(8)) * step;
            in.gpr[7] = kData + 0x800U + static_cast<u32>(values.below(8)) * step;
            if (s.marked('c')) in.gpr[1] = static_cast<u32>(values.below(40));
            if (s.marked('o')) in.gpr[7] = in.gpr[6] + static_cast<u32>(values.below(33)) - 16U;
            in.flags = 0x202U;
            for (const unsigned bit : {0U, 2U, 4U, 6U, 7U, 11U}) in.flags |= static_cast<u32>(values.below(2)) << bit;
            const u32 control_word = (s.marked('X') ? 0x037FU : 0x027FU) |
                                     (s.marked('r') ? static_cast<u32>(values.below(4)) << 10U : 0U);
            const u32 mxcsr = 0x1F80U | (s.marked('m') ? static_cast<u32>(values.below(4)) << 13U : 0U);
            constexpr u32 kTop = 4U;  // four numbers on the x87 stack
            std::memcpy(in.fx, &control_word, 2U);
            in.fx[3] = static_cast<u8>(kTop << 3U);
            in.fx[4] = 0xF0U;
            std::memcpy(in.fx + 24, &mxcsr, 4U);
            double st[4] = {};
            for (u32 i = 0; i < 4U; ++i) {
                u8 block[16];
                values.fill(block, 1);
                st[i] = read<double>(block);
                if (values.below(2) != 0) st[i] = static_cast<double>(static_cast<std::int32_t>(values.integer()));
                if (values.below(6) == 0) st[i] = static_cast<double>(values.below(100)) - 49.5;
                const long double wide = st[i];
                std::memcpy(in.fx + 32U + 16U * i, &wide, 10U);
                st[i] = static_cast<double>(wide);  // without a signalling NaN, as the x87 has it now
            }
            values.fill(in.fx + kXmm, 8);

            // The processor
            std::memcpy(data, data_before.data(), kBlock);
            std::memcpy(stack, stack_before.data(), kBlock);
            control->in = in;
            *at<u32>(kTarget) = s.va;
            g_fault = 0;
            ::alarm(2U);
            if (sigsetjmp(g_after_fault, 1) == 0) obs_test_go32(kStub);
            asm volatile("fninit; cld");
            _mm_setcsr(0x1F80U);
            const bool cpu_fault = g_fault != 0;
            const Registers cpu = control->out;
            std::memcpy(data_cpu.data(), data, kBlock);
            std::memcpy(stack_cpu.data(), stack, kBlock);

            // The translation
            std::memcpy(data, data_before.data(), kBlock);
            std::memcpy(stack, stack_before.data(), kBlock);
            alignas(16) static CpuState ours;
            ours = CpuState{};
            std::memcpy(ours.gpr, in.gpr, sizeof in.gpr);
            ours.cf = in.flags & 1U;
            ours.pf = (in.flags >> 2U) & 1U;
            ours.af = (in.flags >> 4U) & 1U;
            ours.zf = (in.flags >> 6U) & 1U;
            ours.sf = (in.flags >> 7U) & 1U;
            ours.of = (in.flags >> 11U) & 1U;
            std::memcpy(ours.xmm, in.fx + kXmm, 128U);
            ours.mxcsr = mxcsr;
            ours.fpu_cw = static_cast<decltype(ours.fpu_cw)>(control_word);
            ours.fpu_top = kTop;
            for (u32 i = 0; i < 4U; ++i) ours.fpu_st[kTop + i] = st[i];
            ours.arena_base = 0;
            ours.hooks = runtime.hooks();
            ours.teb = kData;
            ours.gpr[4] -= 4U;
            std::memcpy(at<u8>(ours.gpr[4]), &return_va, 4U);
            stopped.clear();
            g_fault = 0;
            ::alarm(2U);
            if (sigsetjmp(g_after_fault, 1) == 0) runtime.run_guest(ours, s.va, return_va);
            ::alarm(0U);
            const bool our_fault = g_fault != 0 || !stopped.empty();

            Differences found;
            if (cpu_fault || our_fault) {
                if (cpu_fault != our_fault) found.add(("fault " + stopped).c_str(), cpu_fault, our_fault);
            } else {
                compare(s, cpu, ours, like_game, found);
                found.memory("memory", data_cpu.data(), data, 0U);
                found.memory("stack", stack_cpu.data(), stack, 0x700U);
            }
            if (!found.text.empty() && wrong++ == 0) first = found.text;
        }
        if (wrong == 0) continue;
        ++failures;
        std::printf("FAIL %s [%s] %d of %d runs, the first:%s\n", s.name.c_str(), s.text.c_str(), wrong, runs, first.c_str());
    }
    std::printf("%d snippets, %d failed\n", tested, failures);
    return failures == 0 && tested > 1000 ? 0 : 1;
}
