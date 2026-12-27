// Always-on 4 GiB 32-bit guest memory arena with built-in LARGEADDRESSAWARE (4 GB patch) headroom.
//
// Design (docs/ARCHITECTURE.md):
// - Reserves a contiguous 4 GiB host virtual address range (`arena_base`) at startup so every
//   lifted x86 memory operand emits a single ARM64 `ADD Xd, Xbase, Waddr, UXTW` with universal
//   Android ROM compatibility (no dependency on low-4 GiB addresses being free).
// - Leaves `[0x00000000, 0x00010000)` unmapped (`PROT_NONE` / `PAGE_NOACCESS`) as a null guard.
// - Grants full 32-bit usable address space up to `0xFFFF0000` (>= 3.5 GiB headroom for heavy
//   Battle Brothers mods such as Legends and Reforged), regardless of whether an exe sets the
//   PE `LARGEADDRESSAWARE` flag.
// - Every Win32/UCRT/GL/Coherent/irrKlang shim accesses guest memory via `guest_ptr<T>()`,
//   `read<T>()`, and `write<T>()` rather than casting guest VAs directly to host pointers.

#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <map>
#include <mutex>
#include <string>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

namespace obs::recomp {

using GuestAddr = std::uint32_t;

class GuestArena {
public:
    static constexpr std::uint64_t kArenaSize = std::uint64_t{1} << 32;  // 4 GiB
    static constexpr GuestAddr kNullGuardEnd = 0x00010000U;              // 64 KiB null guard
    static constexpr GuestAddr kMaxUsableAddr = 0xFFFF0000U;             // 64 KiB top guard
    static constexpr GuestAddr kGranularity = 0x00010000U;               // Win32 64 KiB granule

    GuestArena() = default;
    GuestArena(const GuestArena&) = delete;
    GuestArena& operator=(const GuestArena&) = delete;

    GuestArena(GuestArena&& other) noexcept
        : base_(other.base_),
          initialized_(other.initialized_),
          next_high_cursor_(other.next_high_cursor_),
          committed_(std::move(other.committed_)) {
        other.base_ = nullptr;
        other.initialized_ = false;
    }

    ~GuestArena() { shutdown(); }

    // Reserves the contiguous 4 GiB virtual address space (zero physical RAM committed up front).
    bool init(std::string* error = nullptr) {
        if (initialized_) {
            return true;
        }
#if defined(_WIN32)
        void* p = ::VirtualAlloc(nullptr, static_cast<SIZE_T>(kArenaSize), MEM_RESERVE, PAGE_NOACCESS);
        if (p == nullptr) {
            if (error != nullptr) {
                *error = "VirtualAlloc failed to reserve 4 GiB guest arena";
            }
            return false;
        }
        base_ = static_cast<std::uint8_t*>(p);
#else
        void* p = ::mmap(nullptr, static_cast<std::size_t>(kArenaSize), PROT_NONE,
                         MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (p == MAP_FAILED) {
            if (error != nullptr) {
                *error = "mmap failed to reserve 4 GiB guest arena";
            }
            return false;
        }
        base_ = static_cast<std::uint8_t*>(p);
#endif
        initialized_ = true;
        next_high_cursor_ = 0x20000000U;  // Start general heap/allocations well above main exe
        return true;
    }

    void shutdown() noexcept {
        if (!initialized_ || base_ == nullptr) {
            return;
        }
#if defined(_WIN32)
        (void)::VirtualFree(base_, 0, MEM_RELEASE);
#else
        (void)::munmap(base_, static_cast<std::size_t>(kArenaSize));
#endif
        base_ = nullptr;
        initialized_ = false;
        committed_.clear();
    }

    [[nodiscard]] bool is_initialized() const noexcept { return initialized_ && base_ != nullptr; }
    [[nodiscard]] std::uint64_t base_address() const noexcept {
        return reinterpret_cast<std::uintptr_t>(base_);
    }

    // Checks whether `[addr, addr + size)` lies inside the usable non-guard guest address range.
    [[nodiscard]] static constexpr bool in_usable_range(GuestAddr addr, std::size_t size) noexcept {
        if (addr < kNullGuardEnd) {
            return false;
        }
        const std::uint64_t end = static_cast<std::uint64_t>(addr) + static_cast<std::uint64_t>(size);
        return end >= static_cast<std::uint64_t>(addr) && end <= static_cast<std::uint64_t>(kMaxUsableAddr);
    }

    // Commits `[addr, addr + size)` read-write (rounded to OS page boundaries).
    bool commit_range(GuestAddr addr, std::size_t size, std::string* error = nullptr) {
        if (!is_initialized() || size == 0U || !in_usable_range(addr, size)) {
            if (error != nullptr) {
                *error = "commit_range outside usable 32-bit guest range";
            }
            return false;
        }
        const std::size_t page = host_page_size();
        const std::uint64_t start = static_cast<std::uint64_t>(addr) & ~(static_cast<std::uint64_t>(page) - 1U);
        const std::uint64_t end_raw = static_cast<std::uint64_t>(addr) + size;
        const std::uint64_t end =
            (end_raw + page - 1U) & ~(static_cast<std::uint64_t>(page) - 1U);
        if (start < kNullGuardEnd || end > kMaxUsableAddr) {
            if (error != nullptr) {
                *error = "page-aligned commit_range crosses guard region";
            }
            return false;
        }
        const std::size_t len = static_cast<std::size_t>(end - start);
#if defined(_WIN32)
        if (::VirtualAlloc(base_ + start, len, MEM_COMMIT, PAGE_READWRITE) == nullptr) {
            if (error != nullptr) {
                *error = "VirtualAlloc(MEM_COMMIT) failed inside guest arena";
            }
            return false;
        }
#else
        if (::mprotect(base_ + start, len, PROT_READ | PROT_WRITE) != 0) {
            if (error != nullptr) {
                *error = "mprotect(PROT_READ|PROT_WRITE) failed inside guest arena";
            }
            return false;
        }
#endif
        std::lock_guard<std::mutex> lock(mu_);
        std::size_t& known = committed_[static_cast<GuestAddr>(start)];
        known = std::max<std::size_t>(known, len);  // a part of a region is no new end of it
        return true;
    }

    // Allocates and commits a 64 KiB-aligned region inside the 4 GiB arena (LAA-aware up to ~3.5+ GiB).
    GuestAddr alloc_region(std::size_t size, std::string* error = nullptr) {
        if (!is_initialized() || size == 0U) {
            if (error != nullptr) {
                *error = "invalid alloc_region request";
            }
            return 0U;
        }
        const std::uint64_t aligned =
            (static_cast<std::uint64_t>(size) + kGranularity - 1U) & ~(static_cast<std::uint64_t>(kGranularity) - 1U);
        GuestAddr chosen = 0U;
        {
            std::lock_guard<std::mutex> lock(mu_);
            if (static_cast<std::uint64_t>(next_high_cursor_) + aligned > kMaxUsableAddr) {
                if (error != nullptr) {
                    *error = "guest arena exhausted";
                }
                return 0U;
            }
            chosen = next_high_cursor_;
            next_high_cursor_ = static_cast<GuestAddr>(static_cast<std::uint64_t>(chosen) + aligned);
        }
        if (!commit_range(chosen, static_cast<std::size_t>(aligned), error)) {
            return 0U;
        }
        return chosen;
    }

    // Returns a host pointer for a valid non-null guest address.
    [[nodiscard]] bool is_committed(GuestAddr addr, std::size_t size = 1U) const noexcept {
        if (!is_initialized() || !in_usable_range(addr, size)) return false;
        const std::uint64_t end = static_cast<std::uint64_t>(addr) + static_cast<std::uint64_t>(size);
        std::lock_guard<std::mutex> lock(mu_);
        for (const auto& kv : committed_) {
            const std::uint64_t r_start = static_cast<std::uint64_t>(kv.first);
            const std::uint64_t r_end = r_start + static_cast<std::uint64_t>(kv.second);
            if (static_cast<std::uint64_t>(addr) >= r_start && end <= r_end) {
                return true;
            }
        }
        return false;
    }

    template <typename T = void>
    [[nodiscard]] T* guest_ptr(GuestAddr addr) noexcept {
        if (!is_initialized() || addr < kNullGuardEnd || addr >= kMaxUsableAddr) {
            return nullptr;
        }
        return reinterpret_cast<T*>(base_ + static_cast<std::uintptr_t>(addr));
    }

    template <typename T = void>
    [[nodiscard]] const T* guest_ptr(GuestAddr addr) const noexcept {
        if (!is_initialized() || addr < kNullGuardEnd || addr >= kMaxUsableAddr) {
            return nullptr;
        }
        return reinterpret_cast<const T*>(base_ + static_cast<std::uintptr_t>(addr));
    }

    template <typename T>
    [[nodiscard]] T read(GuestAddr addr) const noexcept {
        T v{};
        const auto* p = guest_ptr<const void>(addr);
        if (p != nullptr && in_usable_range(addr, sizeof(T))) {
            std::memcpy(&v, p, sizeof(T));
        }
        return v;
    }

    template <typename T>
    bool write(GuestAddr addr, const T& v) noexcept {
        auto* p = guest_ptr<void>(addr);
        if (p == nullptr || !in_usable_range(addr, sizeof(T))) {
            return false;
        }
        std::memcpy(p, &v, sizeof(T));
        return true;
    }

    [[nodiscard]] std::string read_cstr(GuestAddr addr, std::size_t max_len = 65536U) const {
        std::string out;
        if (!is_initialized() || addr < kNullGuardEnd || addr >= kMaxUsableAddr) {
            return out;
        }
        const std::uint64_t avail = static_cast<std::uint64_t>(kMaxUsableAddr) - addr;
        const std::size_t limit = static_cast<std::size_t>(std::min<std::uint64_t>(avail, max_len));
        const auto* p = guest_ptr<const char>(addr);
        out.assign(p, ::strnlen(p, limit));
        return out;
    }

    [[nodiscard]] static std::size_t host_page_size() noexcept {
#if defined(_WIN32)
        SYSTEM_INFO si{};
        ::GetSystemInfo(&si);
        return si.dwPageSize != 0 ? static_cast<std::size_t>(si.dwPageSize) : 4096U;
#else
        const long p = ::sysconf(_SC_PAGESIZE);
        return p > 0 ? static_cast<std::size_t>(p) : 4096U;
#endif
    }

private:
    std::uint8_t* base_ = nullptr;
    bool initialized_ = false;
    GuestAddr next_high_cursor_ = 0x20000000U;
    mutable std::mutex mu_;
    std::map<GuestAddr, std::size_t> committed_;
};

}  // namespace obs::recomp
