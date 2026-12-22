// 32-bit translated code host runtime and VA -> GuestFn dispatcher (adapted from OpenWSE2).
//
// Translated batches export `obs_fn_table` (`FnRow[]`) and call host services exclusively through
// `CpuState::hooks` (`RuntimeHooks`) so translated `.so` modules import zero external symbols.

#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "obs/recomp/cpu_state.h"
#include "obs/recomp/guest_arena.h"

namespace obs::recomp {

using GuestFn = void (*)(CpuState*);

struct FnRow {
    std::uint32_t va = 0U;
    std::uint32_t pad = 0U;
    GuestFn fn = nullptr;
};
static_assert(sizeof(FnRow) == 16U);

enum class FaultKind { missing_function, bad_return, unsupported, missing_import, segment };

struct Fault {
    FaultKind kind = FaultKind::missing_function;
    std::uint32_t va = 0U;
    std::uint32_t eip = 0U;
    std::string what;
};

[[nodiscard]] inline const char* fault_name(FaultKind k) noexcept {
    switch (k) {
        case FaultKind::missing_function: return "dispatch to an untranslated VA";
        case FaultKind::bad_return:       return "callee returned to the wrong VA";
        case FaultKind::unsupported:      return "untranslated instruction";
        case FaultKind::missing_import:   return "import with no shim";
        case FaultKind::segment:          return "segment base not provided";
    }
    return "fault";
}

class Runtime {
public:
    static constexpr std::uint32_t kFaultEip = 0xFA017FA0U;
    static constexpr std::uint32_t kSyntheticStubBase = 0x7F000000U;
    static constexpr int kSegFs = 4;
    static constexpr int kSegGs = 5;

    using ImportShim = std::function<void(CpuState&, GuestArena&)>;

    explicit Runtime(GuestArena& arena) : arena_(arena) {
        hooks_.dispatch = &Runtime::hook_dispatch;
        hooks_.import_call = &Runtime::hook_import;
        hooks_.bad_return = &Runtime::hook_bad_return;
        hooks_.unsupported = &Runtime::hook_unsupported;
        hooks_.segment_base = &Runtime::hook_segment;
        hooks_.cpuid = &Runtime::hook_cpuid;
        hooks_.context = this;
        on_fault = [](const Fault& f) {
            std::fprintf(stderr, "openbros recomp: %s at 0x%08x (eip 0x%08x)%s%s\n",
                         fault_name(f.kind), f.va, f.eip, f.what.empty() ? "" : ": ",
                         f.what.c_str());
            std::abort();
        };
    }

    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;

    [[nodiscard]] const RuntimeHooks* hooks() const noexcept { return &hooks_; }
    [[nodiscard]] GuestArena& arena() noexcept { return arena_; }

    void add_table(const FnRow* rows, std::size_t count) {
        for (std::size_t i = 0; i < count; ++i) {
            if (rows[i].va != 0U && rows[i].fn != nullptr) {
                fn_map_.try_emplace(rows[i].va, rows[i].fn);
            }
        }
    }

    [[nodiscard]] GuestFn find(std::uint32_t va) const noexcept {
        const auto it = fn_map_.find(va);
        return it != fn_map_.end() ? it->second : nullptr;
    }

    [[nodiscard]] std::size_t function_count() const noexcept { return fn_map_.size(); }

    // Registers a host shim at a synthetic 32-bit guest VA (`0x7F000000+`) so indirect calls
    // through cached IAT slots (`mov edi, [iat]; call edi`) and dynamic `GetProcAddress` /
    // `wglGetProcAddress` pointers dispatch seamlessly to host shims (thread-safe).
    std::uint32_t register_stub(ImportShim shim) {
        std::unique_lock<std::shared_mutex> lock(stub_mu_);
        const std::uint32_t stub_va = kSyntheticStubBase + next_stub_id_++ * 4U;
        stub_shims_[stub_va] = std::move(shim);
        return stub_va;
    }

    void register_import(std::uint32_t iat_slot_va, ImportShim shim, bool patch_iat = true) {
        if (patch_iat && iat_slot_va != 0U && arena_.is_committed(iat_slot_va, 4U)) {
            const std::uint32_t stub_va = register_stub(shim);
            (void)arena_.write<std::uint32_t>(iat_slot_va, stub_va);
        }
        imports_[iat_slot_va] = std::move(shim);
    }

    // Standard 32-bit cdecl/stdcall/thiscall return helper: pops 32-bit return address + `clean_bytes`.
    void return_from_import(CpuState& s, std::uint32_t clean_bytes = 0U) const noexcept {
        const std::uint32_t ret_va = arena_.read<std::uint32_t>(s.gpr[4]);
        s.gpr[4] += 4U + clean_bytes;
        s.eip = ret_va;
    }

    // Reads the Nth 32-bit stack argument (0-based) for a 32-bit cdecl/stdcall import shim
    // (skipping the 4-byte return address at `[esp]`).
    [[nodiscard]] std::uint32_t stack_arg32(const CpuState& s, std::uint32_t index) const noexcept {
        return arena_.read<std::uint32_t>(s.gpr[4] + 4U + index * 4U);
    }

    std::function<void(const Fault&)> on_fault;

private:
    static Runtime& self(CpuState* s) noexcept {
        return *static_cast<Runtime*>(s->hooks->context);
    }

    static void hook_dispatch(CpuState* s, std::uint32_t va) {
        Runtime& r = self(s);
        if (GuestFn fn = r.find(va)) {
            s->eip = va;
            fn(s);
            return;
        }
        ImportShim shim;
        {
            std::shared_lock<std::shared_mutex> lock(r.stub_mu_);
            if (const auto it = r.stub_shims_.find(va); it != r.stub_shims_.end()) {
                shim = it->second;
            }
        }
        if (shim) {
            shim(*s, r.arena_);
            return;
        }
        r.raise_fault({FaultKind::missing_function, va, s->eip, {}});
        s->eip = kFaultEip;
    }

    static void hook_import(CpuState* s, std::uint32_t slot_va) {
        Runtime& r = self(s);
        const auto it = r.imports_.find(slot_va);
        if (it != r.imports_.end()) {
            it->second(*s, r.arena_);
            return;
        }
        r.raise_fault({FaultKind::missing_import, slot_va, s->eip, {}});
        s->eip = kFaultEip;
    }

    static void hook_bad_return(CpuState* s, std::uint32_t expected) {
        self(s).raise_fault({FaultKind::bad_return, expected, s->eip, {}});
        s->eip = kFaultEip;
    }

    static void hook_unsupported(CpuState* s, std::uint32_t va, const char* what) {
        self(s).raise_fault({FaultKind::unsupported, va, s->eip, what != nullptr ? what : ""});
        s->eip = kFaultEip;
    }

    static std::uint32_t hook_segment(CpuState* s, int segment) {
        if (segment == kSegFs && s->teb != 0U) {
            return s->teb;
        }
        self(s).raise_fault({FaultKind::segment, static_cast<std::uint32_t>(segment), s->eip, {}});
        return 0U;
    }

    static void hook_cpuid(CpuState* s) {
        const std::uint32_t leaf = s->gpr[0];
        if (leaf == 0U) {
            s->gpr[0] = 1U;
            s->gpr[3] = 0x756E6547U;  // "Genu"
            s->gpr[2] = 0x49656E69U;  // "ineI"
            s->gpr[1] = 0x6C65746EU;  // "ntel"
        } else if (leaf == 1U) {
            s->gpr[0] = 0x000206A7U;
            s->gpr[3] = 0x00010800U;
            s->gpr[1] = (1U << 0) | (1U << 9) | (1U << 19);  // SSE3, SSSE3, SSE4.1
            s->gpr[2] = (1U << 0) | (1U << 15) | (1U << 23) | (1U << 25) | (1U << 26);  // FPU, CMOV, MMX, SSE, SSE2
        } else {
            s->gpr[0] = s->gpr[1] = s->gpr[2] = s->gpr[3] = 0U;
        }
    }

    void raise_fault(const Fault& f) {
        if (on_fault) {
            on_fault(f);
        }
    }

    GuestArena& arena_;
    RuntimeHooks hooks_{};
    std::unordered_map<std::uint32_t, GuestFn> fn_map_;
    std::unordered_map<std::uint32_t, ImportShim> imports_;
    mutable std::shared_mutex stub_mu_;
    std::unordered_map<std::uint32_t, ImportShim> stub_shims_;
    std::uint32_t next_stub_id_ = 1U;
};

}  // namespace obs::recomp
