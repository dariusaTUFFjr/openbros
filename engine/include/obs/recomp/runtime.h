// 32-bit translated code host runtime and VA -> GuestFn dispatcher (adapted from OpenWSE2).
//
// Translated batches export `obs_fn_table` (`FnRow[]`) and call host services exclusively through
// `CpuState::hooks` (`RuntimeHooks`) so translated `.so` modules import zero external symbols.

#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <functional>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <string>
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

// Version of the contract between translated code and this runtime (`CpuState`, `RuntimeHooks`).
// Raise it when either changes: modules built for another version are refused.
inline constexpr std::uint32_t kTranslationAbi = 3U;

// Raise it whenever the translator writes other code. Older modules still run: the player is asked to prepare the
// game again. Modules from version 6 on carry it as `obs_translator_version`.
inline constexpr std::uint32_t kCurrentTranslator = 10U;

// A call to a known address outside the module. Every module exports its rows as `obs_link_table`;
// `Runtime::link` fills the cells once, so that these calls need no lookup.
struct LinkRow {
    std::uint32_t va = 0U;         // a function, or the IAT slot of an import
    std::uint32_t is_import = 0U;
    const void** cell = nullptr;   // stays null if there is nothing at `va`: the call then takes the hook
};
static_assert(sizeof(LinkRow) == 16U);

// Exported by every translated module as `obs_batch_info`.
struct BatchInfo {
    std::uint32_t abi = 0U;
    std::uint32_t image_base = 0U;
    std::uint64_t image_hash = 0U;  // `content_hash64` of the source .exe/.dll file
    std::uint32_t index = 0U;       // this module, 0-based, out of
    std::uint32_t count = 0U;       // the modules that make up the image
};
static_assert(sizeof(BatchInfo) == 24U);

enum class FaultKind { missing_function, bad_return, unsupported, missing_import, segment, unhandled_exception };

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
        case FaultKind::unhandled_exception: return "unhandled guest exception";
    }
    return "fault";
}

// Guest VA -> pointer, for the lookup behind every indirect call: one flat array, linear probing, at
// most half full. VA 0 marks an empty slot. Filled before the guest's threads start.
template <typename T>
class VaTable {
public:
    [[nodiscard]] T find(std::uint32_t va) const noexcept {
        if (va == 0U || rows_.empty()) return nullptr;
        for (std::size_t i = index(va);; i = (i + 1U) & (rows_.size() - 1U)) {
            if (rows_[i].va == va) return rows_[i].value;
            if (rows_[i].va == 0U) return nullptr;
        }
    }

    // Returns the slot of `va`, empty (`nullptr`) if it is new.
    T& slot(std::uint32_t va) {
        if ((count_ + 1U) * 2U > rows_.size()) grow();
        std::size_t i = index(va);
        while (rows_[i].va != va && rows_[i].va != 0U) i = (i + 1U) & (rows_.size() - 1U);
        if (rows_[i].va == 0U) {
            rows_[i].va = va;
            ++count_;
        }
        return rows_[i].value;
    }

    [[nodiscard]] std::size_t size() const noexcept { return count_; }

private:
    struct Row {
        std::uint32_t va = 0;
        T value = nullptr;
    };

    [[nodiscard]] std::size_t index(std::uint32_t va) const noexcept {
        return ((va * 0x9E3779B1U) >> 8U) & (rows_.size() - 1U);
    }

    void grow() {
        std::vector<Row> old(rows_.empty() ? 1024U : rows_.size() * 2U);
        old.swap(rows_);
        count_ = 0U;
        for (const Row& r : old) {
            if (r.va != 0U) slot(r.va) = r.value;
        }
    }

    std::vector<Row> rows_;
    std::size_t count_ = 0;
};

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
        hooks_.import_linked = &Runtime::hook_import_linked;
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
                GuestFn& fn = fns_.slot(rows[i].va);
                if (fn == nullptr) fn = rows[i].fn;
            }
        }
    }

    void add_links(const LinkRow* rows, std::size_t count) { links_.emplace_back(rows, count); }

    // Call once after all tables, imports and replacements are in place, before the guest runs.
    void link() {
        for (const auto& [rows, count] : links_) {
            for (std::size_t i = 0; i < count; ++i) {
                *rows[i].cell = rows[i].is_import != 0U
                                    ? static_cast<const void*>(imports_.find(rows[i].va))
                                    : reinterpret_cast<const void*>(fns_.find(rows[i].va));
            }
        }
    }

    [[nodiscard]] GuestFn find(std::uint32_t va) const noexcept { return fns_.find(va); }

    // Puts a native function in place of a translated one, before the guest's threads start. Calls from
    // inside the same translated module do not come here and keep the translated one.
    void replace(std::uint32_t va, GuestFn fn) { fns_.slot(va) = fn; }

    [[nodiscard]] std::size_t function_count() const noexcept { return fns_.size(); }

    // Registers a host shim at a synthetic 32-bit guest VA (`0x7F000000+`) so indirect calls
    // through cached IAT slots (`mov edi, [iat]; call edi`) and dynamic `GetProcAddress` /
    // `wglGetProcAddress` pointers dispatch seamlessly to host shims (thread-safe).
    std::uint32_t register_stub(ImportShim shim) {
        const std::lock_guard<std::mutex> lock(shim_mu_);
        if (next_stub_id_ >= kMaxStubs) {
            std::fprintf(stderr, "openbros recomp: too many host stubs\n");
            std::abort();
        }
        const std::uint32_t id = next_stub_id_++;
        stubs_[id].store(&shims_.emplace_back(std::move(shim)), std::memory_order_release);
        return kSyntheticStubBase + id * 4U;
    }

    void register_import(std::uint32_t iat_slot_va, ImportShim shim, bool patch_iat = true) {
        if (patch_iat && iat_slot_va != 0U && arena_.is_committed(iat_slot_va, 4U)) {
            const std::uint32_t stub_va = register_stub(shim);
            (void)arena_.write<std::uint32_t>(iat_slot_va, stub_va);
        }
        const std::lock_guard<std::mutex> lock(shim_mu_);
        imports_.slot(iat_slot_va) = &shims_.emplace_back(std::move(shim));
    }

    // Standard 32-bit cdecl/stdcall/thiscall return helper: pops 32-bit return address + `clean_bytes`.
    // Does nothing when a guest callback run by the shim already transferred control elsewhere.
    void return_from_import(CpuState& s, std::uint32_t clean_bytes = 0U) const noexcept {
        if (s.unwind_esp != 0U) {
            s.unwind_esp = 0U;
            s.gpr[0] = s.unwind_eax;
            return;
        }
        const std::uint32_t ret_va = arena_.read<std::uint32_t>(s.gpr[4]);
        s.gpr[4] += 4U + clean_bytes;
        s.eip = ret_va;
    }

    // Reads the Nth 32-bit stack argument (0-based) for a 32-bit cdecl/stdcall import shim
    // (skipping the 4-byte return address at `[esp]`).
    [[nodiscard]] std::uint32_t stack_arg32(const CpuState& s, std::uint32_t index) const noexcept {
        return arena_.read<std::uint32_t>(s.gpr[4] + 4U + index * 4U);
    }

    // Runs guest code at `va` until it returns to `return_va`, which the caller pushed at [esp].
    // Returns false if control went elsewhere: a fault (`eip == kFaultEip`) or a transfer to a frame
    // above this call.
    bool run_guest(CpuState& s, std::uint32_t va, std::uint32_t return_va) {
        const std::uint32_t slot = s.gpr[4];
        hook_dispatch(&s, va);
        return resume_at(s, return_va, slot);
    }

    // Calls a guest cdecl or stdcall function from inside a host shim, on the caller's stack below
    // its frame. If the callback transferred control elsewhere, `caller.unwind_esp` is set and the
    // shim must return at once.
    std::uint32_t call_guest(CpuState& caller, std::uint32_t fn_va, std::initializer_list<std::uint32_t> args) {
        constexpr std::uint32_t kSentinel = 0x0000CAFEU;
        CpuState sub = caller;
        sub.gpr[4] = (sub.gpr[4] - 64U) & ~15U;
        for (auto it = args.end(); it != args.begin();) {
            sub.gpr[4] -= 4U;
            arena_.write<std::uint32_t>(sub.gpr[4], *--it);
        }
        sub.gpr[4] -= 4U;
        arena_.write<std::uint32_t>(sub.gpr[4], kSentinel);
        if (!run_guest(sub, fn_va, kSentinel)) {
            adopt_transfer(caller, sub);
            return 0U;
        }
        return sub.gpr[0];
    }

    // Ends the session: every guest thread returns out of its host frames at its next call to the
    // runtime. Shims that block must watch `stopping()`.
    void request_stop() noexcept { stopping_.store(true, std::memory_order_release); }
    [[nodiscard]] bool stopping() const noexcept { return stopping_.load(std::memory_order_acquire); }

    // A host shim ran a callback on `sub`, and `run_guest` returned false: continue `s` from there.
    static void adopt_transfer(CpuState& s, const CpuState& sub) noexcept {
        s = sub;
        s.unwind_esp = 1U;
        s.unwind_eax = sub.gpr[0];
    }

    void raise_fault(const Fault& f) {
        if (on_fault) {
            on_fault(f);
        }
    }

    std::function<void(const Fault&)> on_fault;

private:
    bool leave_if_stopping(CpuState& s) const noexcept {
        if (!stopping()) return false;
        s.unwind_esp = 0U;
        s.eip = kFaultEip;
        return true;
    }

    bool resume_at(CpuState& s, std::uint32_t expected, std::uint32_t slot) {
        while (s.eip != expected) {
            if (s.eip == kFaultEip) return false;
            if (s.gpr[4] > slot) {
                // Either control moved to an outer frame, or the callee was a thunk that popped its
                // own frame and jumped on (`pop eax; pop ecx; xchg eax,[esp]; jmp eax`). The thunk
                // leaves this call's return address on top of the stack.
                if (!arena_.is_committed(s.gpr[4], 4U) ||
                    arena_.read<std::uint32_t>(s.gpr[4]) != expected) {
                    return false;
                }
                slot = s.gpr[4];
            }
            hook_dispatch(&s, s.eip);
        }
        return true;
    }

    [[nodiscard]] const ImportShim* find_stub(std::uint32_t va) const noexcept {
        const std::uint32_t off = va - kSyntheticStubBase;
        if ((off & 3U) != 0U || off / 4U >= kMaxStubs) return nullptr;
        return stubs_[off / 4U].load(std::memory_order_acquire);
    }

    static Runtime& self(CpuState* s) noexcept {
        return *static_cast<Runtime*>(s->hooks->context);
    }

    static void hook_dispatch(CpuState* s, std::uint32_t va) {
        Runtime& r = self(s);
        if (r.leave_if_stopping(*s)) return;
        if (va >= kSyntheticStubBase) {
            if (const ImportShim* shim = r.find_stub(va)) {
                (*shim)(*s, r.arena_);
                (void)r.leave_if_stopping(*s);
                return;
            }
        }
        if (GuestFn fn = r.find(va)) {
            s->eip = va;
            fn(s);
            return;
        }
        r.raise_fault({FaultKind::missing_function, va, s->eip, {}});
        s->eip = kFaultEip;
    }

    static void hook_import(CpuState* s, std::uint32_t slot_va) {
        Runtime& r = self(s);
        if (r.leave_if_stopping(*s)) return;
        if (const ImportShim* shim = r.imports_.find(slot_va)) {
            (*shim)(*s, r.arena_);
            (void)r.leave_if_stopping(*s);
            return;
        }
        r.raise_fault({FaultKind::missing_import, slot_va, s->eip, {}});
        s->eip = kFaultEip;
    }

    static void hook_import_linked(CpuState* s, const void* shim) {
        Runtime& r = self(s);
        if (r.leave_if_stopping(*s)) return;
        (*static_cast<const ImportShim*>(shim))(*s, r.arena_);
        (void)r.leave_if_stopping(*s);
    }

    static std::uint32_t hook_bad_return(CpuState* s, std::uint32_t expected, std::uint32_t slot) {
        return self(s).resume_at(*s, expected, slot) ? 1U : 0U;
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
            s->gpr[2] = (1U << 0) | (1U << 15) | (1U << 25) | (1U << 26);  // FPU, CMOV, SSE, SSE2 (MMX is not translated)
        } else {
            s->gpr[0] = s->gpr[1] = s->gpr[2] = s->gpr[3] = 0U;
        }
    }

    GuestArena& arena_;
    RuntimeHooks hooks_{};
    std::vector<std::pair<const LinkRow*, std::size_t>> links_;
    static constexpr std::uint32_t kMaxStubs = 65536U;
    VaTable<GuestFn> fns_;
    std::mutex shim_mu_;  // for adding shims; calls take no lock
    std::deque<ImportShim> shims_;  // owns them: entries never move
    VaTable<const ImportShim*> imports_;
    std::unique_ptr<std::atomic<const ImportShim*>[]> stubs_ =
        std::make_unique<std::atomic<const ImportShim*>[]>(kMaxStubs);
    std::uint32_t next_stub_id_ = 1U;
    std::atomic<bool> stopping_{false};
};

}  // namespace obs::recomp
