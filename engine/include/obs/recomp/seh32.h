// 32-bit Win32 stack-chained Structured Exception Handling (`FS:[0]` NT_TIB chain).
//
// Implements KERNEL32 `RaiseException` and `RtlUnwind` over `GuestArena` so translated
// `vcruntime140.dll` (`__CxxFrameHandler3`, `_except_handler4_common`, `_CxxThrowException`)
// runs verbatim with exact 32-bit `EXCEPTION_RECORD`, `CONTEXT`, and `EXCEPTION_REGISTRATION_RECORD`
// layouts.

#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <cstdio>

#include "obs/recomp/cpu_state.h"
#include "obs/recomp/guest_arena.h"
#include "obs/recomp/runtime.h"
#include "obs/recomp/teb32.h"

namespace obs::recomp::seh32 {

// 32-bit EXCEPTION_RECORD (80 bytes).
struct ExceptionRecord32 {
    std::uint32_t exception_code = 0U;
    std::uint32_t exception_flags = 0U;
    std::uint32_t exception_record = 0U;
    std::uint32_t exception_address = 0U;
    std::uint32_t number_parameters = 0U;
    std::uint32_t exception_information[15] = {};
};
static_assert(sizeof(ExceptionRecord32) == 80U);

// 32-bit EXCEPTION_REGISTRATION_RECORD on guest stack, linked from `fs:[0x00]`.
struct RegistrationRecord32 {
    std::uint32_t next = teb32::kSehChainEnd;
    std::uint32_t handler = 0U;
};
static_assert(sizeof(RegistrationRecord32) == 8U);

// 32-bit x86 CONTEXT offsets (winnt.h, sizeof = 0x2CC).
namespace ctx32 {
inline constexpr std::uint32_t flags = 0x00U;
inline constexpr std::uint32_t edi = 0x9CU;
inline constexpr std::uint32_t esi = 0xA0U;
inline constexpr std::uint32_t ebx = 0xA4U;
inline constexpr std::uint32_t edx = 0xA8U;
inline constexpr std::uint32_t ecx = 0xACU;
inline constexpr std::uint32_t eax = 0xB0U;
inline constexpr std::uint32_t ebp = 0xB4U;
inline constexpr std::uint32_t eip = 0xB8U;
inline constexpr std::uint32_t eflags = 0xC0U;
inline constexpr std::uint32_t esp = 0xC4U;
inline constexpr std::uint32_t size = 0x2CCU;
}  // namespace ctx32

inline constexpr std::uint32_t kExceptionUnwinding = 0x02U;
inline constexpr std::uint32_t kExceptionExitUnwind = 0x04U;
inline constexpr std::uint32_t kExceptionContinueExecution = 0U;
inline constexpr std::uint32_t kExceptionContinueSearch = 1U;
inline constexpr std::uint32_t kContextFull = 0x00010007U;

inline void write_context32(GuestArena& arena, GuestAddr va, const CpuState& s) {
    if (auto* p = arena.guest_ptr(va)) {
        std::memset(p, 0, ctx32::size);
    }
    arena.write<std::uint32_t>(va + ctx32::flags, kContextFull);
    arena.write<std::uint32_t>(va + ctx32::eax, s.gpr[0]);
    arena.write<std::uint32_t>(va + ctx32::ecx, s.gpr[1]);
    arena.write<std::uint32_t>(va + ctx32::edx, s.gpr[2]);
    arena.write<std::uint32_t>(va + ctx32::ebx, s.gpr[3]);
    arena.write<std::uint32_t>(va + ctx32::esp, s.gpr[4]);
    arena.write<std::uint32_t>(va + ctx32::ebp, s.gpr[5]);
    arena.write<std::uint32_t>(va + ctx32::esi, s.gpr[6]);
    arena.write<std::uint32_t>(va + ctx32::edi, s.gpr[7]);
    arena.write<std::uint32_t>(va + ctx32::eip, s.eip);
    const std::uint32_t ef = 0x202U | (s.cf ? 1U : 0U) | (s.pf ? 4U : 0U) | (s.af ? 0x10U : 0U) |
                             (s.zf ? 0x40U : 0U) | (s.sf ? 0x80U : 0U) | (s.df ? 0x400U : 0U) |
                             (s.of ? 0x800U : 0U);
    arena.write<std::uint32_t>(va + ctx32::eflags, ef);
}

inline void read_context32(const GuestArena& arena, GuestAddr va, CpuState& s) {
    s.gpr[0] = arena.read<std::uint32_t>(va + ctx32::eax);
    s.gpr[1] = arena.read<std::uint32_t>(va + ctx32::ecx);
    s.gpr[2] = arena.read<std::uint32_t>(va + ctx32::edx);
    s.gpr[3] = arena.read<std::uint32_t>(va + ctx32::ebx);
    s.gpr[4] = arena.read<std::uint32_t>(va + ctx32::esp);
    s.gpr[5] = arena.read<std::uint32_t>(va + ctx32::ebp);
    s.gpr[6] = arena.read<std::uint32_t>(va + ctx32::esi);
    s.gpr[7] = arena.read<std::uint32_t>(va + ctx32::edi);
    s.eip = arena.read<std::uint32_t>(va + ctx32::eip);
    const std::uint32_t ef = arena.read<std::uint32_t>(va + ctx32::eflags);
    s.cf = (ef & 1U) != 0U;
    s.pf = (ef & 4U) != 0U;
    s.af = (ef & 0x10U) != 0U;
    s.zf = (ef & 0x40U) != 0U;
    s.sf = (ef & 0x80U) != 0U;
    s.df = (ef & 0x400U) != 0U;
    s.of = (ef & 0x800U) != 0U;
}

// Invokes a 32-bit cdecl SEH handler:
//   EXCEPTION_DISPOSITION handler(ExceptionRecord*, EstablisherFrame*, Context*, DispatcherContext*)
// `stack_va` is the top of the handler's stack; it must lie below the exception record and context.
// When the handler never returns (it entered a catch block and jumped to the continuation), `caller`
// becomes the state to resume with and `caller.unwind_esp` is set.
inline std::uint32_t invoke_seh_handler(Runtime& rt, CpuState& caller, GuestAddr stack_va, GuestAddr handler_va,
                                        GuestAddr rec_va, GuestAddr frame_va, GuestAddr ctx_va,
                                        GuestAddr disp_va) {
    if (rt.find(handler_va) == nullptr) {
        return kExceptionContinueSearch;
    }
    CpuState sub = caller;
    auto& arena = rt.arena();
    constexpr std::uint32_t kSentinel = 0x0000F00DU;
    sub.gpr[4] = (stack_va - 64U) & ~15U;
    sub.gpr[4] -= 4U; arena.write<std::uint32_t>(sub.gpr[4], disp_va);
    sub.gpr[4] -= 4U; arena.write<std::uint32_t>(sub.gpr[4], ctx_va);
    sub.gpr[4] -= 4U; arena.write<std::uint32_t>(sub.gpr[4], frame_va);
    sub.gpr[4] -= 4U; arena.write<std::uint32_t>(sub.gpr[4], rec_va);
    sub.gpr[4] -= 4U; arena.write<std::uint32_t>(sub.gpr[4], kSentinel);
    if (!rt.run_guest(sub, handler_va, kSentinel)) {
        Runtime::adopt_transfer(caller, sub);
        return kExceptionContinueSearch;
    }
    return sub.gpr[0];
}

// Walks `fs:[0]` unwinding handlers up to `target_frame` (`RtlUnwind` semantics).
inline void rtl_unwind32(Runtime& rt, CpuState& s, GuestAddr target_frame, GuestAddr target_ip,
                         GuestAddr rec_va, std::uint32_t return_value) {
    auto& arena = rt.arena();
    if (s.teb == 0U) return;

    // Build a temporary EXCEPTION_RECORD if caller passed null.
    GuestAddr scratch_sp = (s.gpr[4] - 0x400U) & ~15U;
    GuestAddr active_rec = rec_va;
    if (active_rec == 0U) {
        active_rec = scratch_sp;
        ExceptionRecord32 tmp{};
        tmp.exception_code = 0xC0000027U;  // STATUS_UNWIND
        tmp.exception_flags = kExceptionUnwinding | (target_frame == 0U ? kExceptionExitUnwind : 0U);
        arena.write<ExceptionRecord32>(active_rec, tmp);
    } else {
        auto r = arena.read<ExceptionRecord32>(active_rec);
        r.exception_flags |= kExceptionUnwinding | (target_frame == 0U ? kExceptionExitUnwind : 0U);
        arena.write<ExceptionRecord32>(active_rec, r);
    }

    const GuestAddr ctx_va = scratch_sp + 0x80U;
    const GuestAddr disp_va = scratch_sp + 0x380U;
    write_context32(arena, ctx_va, s);
    arena.write<std::uint32_t>(disp_va, 0U);

    GuestAddr node = arena.read<std::uint32_t>(s.teb + teb32::tebo::seh_head);
    int guard = 0;
    while (node != teb32::kSehChainEnd && node != 0U && node != target_frame && guard++ < 256) {
        const auto reg = arena.read<RegistrationRecord32>(node);
        arena.write<std::uint32_t>(s.teb + teb32::tebo::seh_head, reg.next);
        (void)invoke_seh_handler(rt, s, scratch_sp, reg.handler, active_rec, node, ctx_va, disp_va);
        if (s.unwind_esp != 0U) return;  // a termination handler transferred control
        node = reg.next;
    }
    // On x86 RtlUnwind returns to its caller; `target_ip` is only a hint and equals that address.
    (void)target_ip;
    s.gpr[0] = return_value;
}

// Implements KERNEL32 `RaiseException(code, flags, nArgs, argsPtr)` (stdcall, 16 bytes).
inline void raise_exception32(Runtime& rt, CpuState& s) {
    auto& arena = rt.arena();
    const std::uint32_t code = rt.stack_arg32(s, 0U);
    const std::uint32_t flags = rt.stack_arg32(s, 1U);
    const std::uint32_t nargs = rt.stack_arg32(s, 2U);
    const std::uint32_t args_va = rt.stack_arg32(s, 3U);
    const std::uint32_t ret_va = arena.read<std::uint32_t>(s.gpr[4]);

    if (s.teb == 0U) {
        std::fprintf(stderr, "openbros seh32: RaiseException(0x%08x) with no TEB\n", code);
        rt.return_from_import(s, 16U);
        return;
    }

    const GuestAddr scratch = (s.gpr[4] - 0x480U) & ~15U;
    const GuestAddr rec_va = scratch;
    const GuestAddr ctx_va = scratch + 0x80U;
    const GuestAddr disp_va = scratch + 0x380U;

    ExceptionRecord32 rec{};
    rec.exception_code = code;
    rec.exception_flags = flags & 1U;
    rec.exception_address = ret_va;
    rec.number_parameters = nargs > 15U ? 15U : nargs;
    if (args_va != 0U) {
        for (std::uint32_t i = 0; i < rec.number_parameters; ++i) {
            rec.exception_information[i] = arena.read<std::uint32_t>(args_va + i * 4U);
        }
    }
    arena.write<ExceptionRecord32>(rec_va, rec);

    CpuState caller = s;
    caller.eip = ret_va;
    caller.gpr[4] += 20U;
    write_context32(arena, ctx_va, caller);
    arena.write<std::uint32_t>(disp_va, 0U);

    GuestAddr node = arena.read<std::uint32_t>(s.teb + teb32::tebo::seh_head);
    int guard = 0;
    while (node != teb32::kSehChainEnd && node != 0U && guard++ < 256) {
        const auto reg = arena.read<RegistrationRecord32>(node);
        const std::uint32_t disp =
            invoke_seh_handler(rt, caller, scratch, reg.handler, rec_va, node, ctx_va, disp_va);
        if (caller.unwind_esp != 0U) {
            s = caller;
            s.unwind_esp = 0U;
            return;
        }
        if (disp == kExceptionContinueExecution) {
            read_context32(arena, ctx_va, s);
            return;
        }
        node = reg.next;
    }

    if (code == 0x406D1388U) {  // MSVC "set thread name" notification: nothing to handle
        rt.return_from_import(s, 16U);
        return;
    }
    char what[32];
    std::snprintf(what, sizeof(what), "code 0x%08x", code);
    rt.raise_fault({FaultKind::unhandled_exception, ret_va, s.eip, what});
    s.eip = Runtime::kFaultEip;
}

}  // namespace obs::recomp::seh32
