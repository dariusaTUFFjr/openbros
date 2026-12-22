// 32-bit Win32 Thread Environment Block (`FS:[0]` NT_TIB), PEB, and TLS slots inside GuestArena.
//
// Offsets follow the documented 32-bit Windows `NT_TIB` / `TEB` / `PEB` layouts (winnt.h):
//   fs:[0x00]  ExceptionList (SEH stack-chain head, initially 0xFFFFFFFF)
//   fs:[0x04]  StackBase
//   fs:[0x08]  StackLimit
//   fs:[0x18]  Self (32-bit guest VA of this TEB)
//   fs:[0x20]  ClientId.UniqueProcess
//   fs:[0x24]  ClientId.UniqueThread
//   fs:[0x2C]  ThreadLocalStoragePointer
//   fs:[0x30]  ProcessEnvironmentBlock (PEB)
//   fs:[0x34]  LastErrorValue
//   fs:[0xE10] TlsSlots[64] (each 4 bytes)

#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "obs/recomp/cpu_state.h"
#include "obs/recomp/guest_arena.h"

namespace obs::recomp::teb32 {

namespace tebo {
inline constexpr std::uint32_t seh_head = 0x00U;
inline constexpr std::uint32_t stack_base = 0x04U;
inline constexpr std::uint32_t stack_limit = 0x08U;
inline constexpr std::uint32_t self = 0x18U;
inline constexpr std::uint32_t client_pid = 0x20U;
inline constexpr std::uint32_t client_tid = 0x24U;
inline constexpr std::uint32_t tls_pointer = 0x2CU;
inline constexpr std::uint32_t peb = 0x30U;
inline constexpr std::uint32_t last_error = 0x34U;
inline constexpr std::uint32_t tls_slots = 0xE10U;
inline constexpr std::uint32_t size = 0x1000U;
}  // namespace tebo

namespace pebo {
inline constexpr std::uint32_t being_debugged = 0x02U;
inline constexpr std::uint32_t image_base = 0x08U;
inline constexpr std::uint32_t process_heap = 0x18U;
inline constexpr std::uint32_t size = 0x1000U;
}  // namespace pebo

inline constexpr std::uint32_t kSehChainEnd = 0xFFFFFFFFU;
inline constexpr std::uint32_t kTlsOutOfIndexes = 0xFFFFFFFFU;
inline constexpr std::uint32_t kTlsSlotCount = 64U;

struct ThreadEnv32 {
    GuestAddr teb_va = 0U;
    GuestAddr peb_va = 0U;
    std::uint32_t pid = 0x1000U;
    std::uint32_t tid = 1U;
};

class ProcessEnv32 {
public:
    explicit ProcessEnv32(GuestArena& arena) : arena_(arena) {}

    bool init(GuestAddr main_image_base, std::string* error = nullptr) {
        if (peb_va_ != 0U) {
            return true;
        }
        peb_va_ = arena_.alloc_region(pebo::size, error);
        if (peb_va_ == 0U) {
            return false;
        }
        std::memset(arena_.guest_ptr(peb_va_), 0, pebo::size);
        arena_.write<std::uint8_t>(peb_va_ + pebo::being_debugged, 0U);
        arena_.write<std::uint32_t>(peb_va_ + pebo::image_base, main_image_base);
        return true;
    }

    bool create_thread(GuestAddr stack_base, GuestAddr stack_limit, ThreadEnv32& out,
                       std::string* error = nullptr) {
        if (peb_va_ == 0U && !init(0x00400000U, error)) {
            return false;
        }
        const GuestAddr teb_va = arena_.alloc_region(tebo::size, error);
        if (teb_va == 0U) {
            return false;
        }
        std::memset(arena_.guest_ptr(teb_va), 0, tebo::size);
        // Static TLS pointer array (`fs:[0x2C]`): up to 64 module TLS slots. Slot 0 gets a
        // default 4 KiB block until `attach_pe_tls` populates PE32 `.tls` templates.
        const GuestAddr tls_array_va = arena_.alloc_region(0x1000U, error);
        const GuestAddr tls_block_va = arena_.alloc_region(0x1000U, error);
        if (tls_array_va == 0U || tls_block_va == 0U) {
            return false;
        }
        std::memset(arena_.guest_ptr(tls_array_va), 0, 0x1000U);
        std::memset(arena_.guest_ptr(tls_block_va), 0, 0x1000U);
        arena_.write<std::uint32_t>(tls_array_va, tls_block_va);

        const std::uint32_t tid = next_tid_.fetch_add(1U);
        arena_.write<std::uint32_t>(teb_va + tebo::seh_head, kSehChainEnd);
        arena_.write<std::uint32_t>(teb_va + tebo::stack_base, stack_base);
        arena_.write<std::uint32_t>(teb_va + tebo::stack_limit, stack_limit);
        arena_.write<std::uint32_t>(teb_va + tebo::self, teb_va);
        arena_.write<std::uint32_t>(teb_va + tebo::client_pid, pid_);
        arena_.write<std::uint32_t>(teb_va + tebo::client_tid, tid);
        arena_.write<std::uint32_t>(teb_va + tebo::tls_pointer, tls_array_va);
        arena_.write<std::uint32_t>(teb_va + tebo::peb, peb_va_);
        arena_.write<std::uint32_t>(teb_va + tebo::last_error, 0U);
        out = {teb_va, peb_va_, pid_, tid};
        return true;
    }

    // Loads a PE32 `IMAGE_TLS_DIRECTORY32` template into `fs:[0x2C]` for `teb_va`, writes the
    // assigned static TLS module index to `AddressOfIndex`, and optionally collects TLS callbacks.
    bool attach_pe_tls(GuestAddr teb_va, GuestAddr tls_dir_va,
                       std::vector<GuestAddr>* callbacks_out = nullptr,
                       std::string* error = nullptr) {
        if (teb_va == 0U || tls_dir_va == 0U) return false;
        const GuestAddr tls_array_va = arena_.read<std::uint32_t>(teb_va + tebo::tls_pointer);
        if (tls_array_va == 0U) return false;

        const GuestAddr start_raw = arena_.read<std::uint32_t>(tls_dir_va + 0x00U);
        const GuestAddr end_raw = arena_.read<std::uint32_t>(tls_dir_va + 0x04U);
        const GuestAddr addr_index = arena_.read<std::uint32_t>(tls_dir_va + 0x08U);
        const GuestAddr addr_callbacks = arena_.read<std::uint32_t>(tls_dir_va + 0x0CU);
        const std::uint32_t zero_fill = arena_.read<std::uint32_t>(tls_dir_va + 0x10U);

        const std::uint32_t raw_size = (end_raw > start_raw) ? (end_raw - start_raw) : 0U;
        const std::uint32_t total_size = std::max<std::uint32_t>(0x1000U, raw_size + zero_fill);
        const GuestAddr block_va = arena_.alloc_region(total_size, error);
        if (block_va == 0U) return false;
        std::memset(arena_.guest_ptr(block_va), 0, total_size);
        if (raw_size > 0U && start_raw != 0U) {
            std::memcpy(arena_.guest_ptr(block_va), arena_.guest_ptr(start_raw), raw_size);
        }

        const std::uint32_t mod_idx = next_static_tls_idx_++;
        arena_.write<std::uint32_t>(tls_array_va + mod_idx * 4U, block_va);
        static_tls_templates_.push_back({mod_idx, start_raw, raw_size, total_size});
        if (addr_index != 0U) {
            arena_.write<std::uint32_t>(addr_index, mod_idx);
        }
        if (callbacks_out != nullptr && addr_callbacks != 0U) {
            for (std::uint32_t p = addr_callbacks; ; p += 4U) {
                const GuestAddr cb = arena_.read<std::uint32_t>(p);
                if (cb == 0U) break;
                callbacks_out->push_back(cb);
            }
        }
        return true;
    }

    // Populates all recorded PE32 `.tls` template blocks onto a newly spawned worker thread TEB.
    bool init_thread_pe_tls(GuestAddr dst_teb_va, std::string* error = nullptr) {
        if (dst_teb_va == 0U) return false;
        const GuestAddr tls_array_va = arena_.read<std::uint32_t>(dst_teb_va + tebo::tls_pointer);
        if (tls_array_va == 0U) return false;
        std::lock_guard<std::mutex> lock(tls_mu_);
        for (const auto& t : static_tls_templates_) {
            const GuestAddr block_va = arena_.alloc_region(t.total_size, error);
            if (block_va == 0U) return false;
            std::memset(arena_.guest_ptr(block_va), 0, t.total_size);
            if (t.raw_size > 0U && t.start_raw != 0U) {
                std::memcpy(arena_.guest_ptr(block_va), arena_.guest_ptr(t.start_raw), t.raw_size);
            }
            arena_.write<std::uint32_t>(tls_array_va + t.mod_idx * 4U, block_va);
        }
        return true;
    }

    std::uint32_t tls_alloc() {
        std::lock_guard<std::mutex> lock(tls_mu_);
        for (std::uint32_t i = 0; i < kTlsSlotCount; ++i) {
            if (!tls_used_[i]) {
                tls_used_[i] = true;
                return i;
            }
        }
        return kTlsOutOfIndexes;
    }

    bool tls_free(std::uint32_t idx) {
        std::lock_guard<std::mutex> lock(tls_mu_);
        if (idx >= kTlsSlotCount || !tls_used_[idx]) {
            return false;
        }
        tls_used_[idx] = false;
        return true;
    }

    bool tls_set(GuestAddr teb_va, std::uint32_t idx, std::uint32_t val) {
        if (teb_va == 0U || idx >= kTlsSlotCount) {
            return false;
        }
        return arena_.write<std::uint32_t>(teb_va + tebo::tls_slots + idx * 4U, val);
    }

    std::uint32_t tls_get(GuestAddr teb_va, std::uint32_t idx) const {
        if (teb_va == 0U || idx >= kTlsSlotCount) {
            return 0U;
        }
        return arena_.read<std::uint32_t>(teb_va + tebo::tls_slots + idx * 4U);
    }

    void set_last_error(GuestAddr teb_va, std::uint32_t err) noexcept {
        if (teb_va != 0U) {
            (void)arena_.write<std::uint32_t>(teb_va + tebo::last_error, err);
        }
    }

    [[nodiscard]] std::uint32_t get_last_error(GuestAddr teb_va) const noexcept {
        return teb_va != 0U ? arena_.read<std::uint32_t>(teb_va + tebo::last_error) : 0U;
    }

    [[nodiscard]] GuestAddr peb_va() const noexcept { return peb_va_; }

private:
    struct StaticTlsTemplate {
        std::uint32_t mod_idx = 0U;
        GuestAddr start_raw = 0U;
        std::uint32_t raw_size = 0U;
        std::uint32_t total_size = 0x1000U;
    };

    GuestArena& arena_;
    GuestAddr peb_va_ = 0U;
    std::uint32_t pid_ = 0x1000U;
    std::atomic<std::uint32_t> next_tid_{1U};
    std::uint32_t next_static_tls_idx_ = 0U;
    std::vector<StaticTlsTemplate> static_tls_templates_;
    std::mutex tls_mu_;
    std::array<bool, kTlsSlotCount> tls_used_{};
};

}  // namespace obs::recomp::teb32
