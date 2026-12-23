// 32-bit x86 guest CPU state for translated Battle Brothers code (adapted from OpenWSE2).
//
// Translated functions share the uniform ABI `void fn(CpuState*)`. Every field offset is pinned
// with `static_assert` so the LLVM 18 PE32 lifter can address registers, flags, SSE2, x87 FPU,
// `arena_base`, TEB (`fs:`), and `RuntimeHooks` directly by constant byte offset.

#pragma once

#include <cstddef>
#include <cstdint>

namespace obs::recomp {

struct CpuState;

struct RuntimeHooks {
    // Indirect call/jump target `va` (esp already holds the 32-bit return address for a call).
    void (*dispatch)(CpuState* state, std::uint32_t va) = nullptr;
    // Call through an IAT slot at `slot_va` (Win32 / UCRT / GL / Coherent / irrKlang shims).
    void (*import_call)(CpuState* state, std::uint32_t slot_va) = nullptr;
    // Callee left `state->eip` != `expected` (the return address pushed at `slot`). Finishes a
    // non-local transfer that belongs to this call and returns 1 once eip == `expected`, or returns
    // 0 when the transfer belongs to an outer frame and the calling function must return as well.
    std::uint32_t (*bad_return)(CpuState* state, std::uint32_t expected, std::uint32_t slot) = nullptr;
    // Instruction or dynamic target not lifted offline.
    void (*unsupported)(CpuState* state, std::uint32_t va, const char* what) = nullptr;
    // `fs:`/`gs:` segment base (32-bit Win32 TEB uses `fs:`).
    std::uint32_t (*segment_base)(CpuState* state, int segment) = nullptr;
    // CPUID leaf eax / sub-leaf ecx with fixed deterministic CPU feature profile.
    void (*cpuid)(CpuState* state) = nullptr;
    // Like `import_call`, with the shim that `Runtime::link` found beforehand.
    void (*import_linked)(CpuState* state, const void* shim) = nullptr;
    // Owner of this table (`obs::recomp::Runtime`).
    void* context = nullptr;
};

struct alignas(16) CpuState {
    // 0: 8 x86-32 GPRs (eax ecx edx ebx esp ebp esi edi) stored in 32-bit slots.
    std::uint32_t gpr[8] = {};
    std::uint32_t eip = 0;       // 32
    std::uint32_t pad_eip = 0;   // 36
    bool cf = false;             // 40
    bool pf = false;             // 41
    bool zf = false;             // 42
    bool sf = false;             // 43
    bool of = false;             // 44
    bool af = false;             // 45
    bool df = false;             // 46
    std::uint8_t pad0 = 0;       // 47

    // 48: SSE2 XMM0..XMM7 (16-byte aligned).
    alignas(16) std::uint8_t xmm[8][16] = {};
    std::uint32_t mxcsr = 0x1F80U;  // 176: round-to-nearest, all exceptions masked
    std::uint32_t pad1 = 0;         // 180

    // 184: x87 FPU stack (needed for MSVC 32-bit x87 ops, `_CIatan2`, `_CIfmod`).
    double fpu_st[8] = {};          // 184..247
    std::uint16_t fpu_cw = 0x027FU; // 248: default Win32 x87 control word (53-bit precision)
    std::uint16_t fpu_sw = 0;       // 250: status word
    std::uint16_t fpu_tw = 0xFFFFU; // 252: tag word (all empty)
    std::uint8_t fpu_top = 0;       // 254: stack top index (0..7)
    std::uint8_t pad2 = 0;          // 255

    // 256: Host base address of the contiguous 4 GiB GuestArena (`ADD Xd, Xbase, Waddr, UXTW`).
    std::uint64_t arena_base = 0;
    // 264: Runtime hook dispatch table (translated modules import zero external symbols).
    const RuntimeHooks* hooks = nullptr;
    // 272: 32-bit guest VA of this thread's TEB (`fs:` base, `NT_TIB` at `fs:[0]`).
    std::uint32_t teb = 0;
    // 276: Non-zero after a guest callback run by a host shim left through a non-local transfer:
    // the shim must not pop its own return address (`Runtime::return_from_import`).
    std::uint32_t unwind_esp = 0;
    std::uint32_t unwind_eax = 0;   // 280: eax to restore when that transfer resumes
    std::uint32_t pad3 = 0;         // 284 (keep 16-byte struct alignment)
};

namespace cpu_offset {
inline constexpr std::size_t gpr = 0;
inline constexpr std::size_t eip = 32;
inline constexpr std::size_t cf = 40;
inline constexpr std::size_t pf = 41;
inline constexpr std::size_t zf = 42;
inline constexpr std::size_t sf = 43;
inline constexpr std::size_t of = 44;
inline constexpr std::size_t af = 45;
inline constexpr std::size_t df = 46;
inline constexpr std::size_t xmm = 48;
inline constexpr std::size_t mxcsr = 176;
inline constexpr std::size_t fpu_st = 184;
inline constexpr std::size_t fpu_cw = 248;
inline constexpr std::size_t fpu_sw = 250;
inline constexpr std::size_t fpu_tw = 252;
inline constexpr std::size_t fpu_top = 254;
inline constexpr std::size_t arena_base = 256;
inline constexpr std::size_t hooks = 264;
inline constexpr std::size_t teb = 272;
inline constexpr std::size_t unwind_esp = 276;
}  // namespace cpu_offset

static_assert(offsetof(CpuState, gpr) == cpu_offset::gpr);
static_assert(offsetof(CpuState, eip) == cpu_offset::eip);
static_assert(offsetof(CpuState, cf) == cpu_offset::cf);
static_assert(offsetof(CpuState, df) == cpu_offset::df);
static_assert(offsetof(CpuState, xmm) == cpu_offset::xmm);
static_assert(offsetof(CpuState, mxcsr) == cpu_offset::mxcsr);
static_assert(offsetof(CpuState, fpu_st) == cpu_offset::fpu_st);
static_assert(offsetof(CpuState, fpu_cw) == cpu_offset::fpu_cw);
static_assert(offsetof(CpuState, fpu_top) == cpu_offset::fpu_top);
static_assert(offsetof(CpuState, arena_base) == cpu_offset::arena_base);
static_assert(offsetof(CpuState, hooks) == cpu_offset::hooks);
static_assert(offsetof(CpuState, teb) == cpu_offset::teb);
static_assert(offsetof(CpuState, unwind_esp) == cpu_offset::unwind_esp);
static_assert(sizeof(CpuState) == 288);

// x87 stack helpers for interpreter / CTest parity checks.
inline void fpu_push(CpuState& s, double value) noexcept {
    s.fpu_top = static_cast<std::uint8_t>((s.fpu_top - 1U) & 7U);
    s.fpu_st[s.fpu_top] = value;
    s.fpu_tw &= static_cast<std::uint16_t>(~(3U << (s.fpu_top * 2U)));
}

inline double fpu_pop(CpuState& s) noexcept {
    const double v = s.fpu_st[s.fpu_top];
    s.fpu_tw |= static_cast<std::uint16_t>(3U << (s.fpu_top * 2U));
    s.fpu_top = static_cast<std::uint8_t>((s.fpu_top + 1U) & 7U);
    return v;
}

inline double& fpu_st_ref(CpuState& s, std::uint8_t i) noexcept {
    return s.fpu_st[(s.fpu_top + i) & 7U];
}

}  // namespace obs::recomp
