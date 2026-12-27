// Thread-safe 32-bit guest heap allocator inside GuestArena (full 3.5+ GiB LAA headroom).
// Supports malloc / calloc / realloc / free / _msize / HeapAlloc / HeapFree with 16-byte alignment
// and free-list reuse so long sessions and heavy mods (Legends/Reforged) do not fragment the arena.

#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <vector>

#ifndef _WIN32
#include <sys/mman.h>
#include <unistd.h>
#endif

#include "obs/recomp/guest_arena.h"

namespace obs::recomp {

class GuestHeap {
public:
    static constexpr std::uint32_t kHeaderMagic = 0x4F425348U;  // "OBSH"
    static constexpr std::uint32_t kHeaderSize = 16U;           // 16-byte aligned payload
    static constexpr std::size_t kChunkSize = 4U * 1024U * 1024U;  // 4 MiB arena slabs

    explicit GuestHeap(GuestArena& arena) : arena_(arena) {}

    GuestAddr alloc(std::size_t size, bool zero_init = false) {
        const std::size_t req = size == 0U ? 16U : ((size + 15U) & ~std::size_t{15U});
        std::lock_guard<std::mutex> lock(mu_);

        if (req <= kSmallMax) {
            auto& list = small_free_[req / 16U];
            if (list.size() > held_back(req)) {
                const GuestAddr payload = list.front();
                list.pop_front();
                write_header(payload, static_cast<std::uint32_t>(req), true);
                std::memset(arena_.guest_ptr(payload), 0, req);
                // It was not used for thousands of calls, so it has left the processor's cache: fetch the next one.
                if (!list.empty()) __builtin_prefetch(arena_.guest_ptr(list.front() - kHeaderSize), 1);
                return payload;
            }
        }

        // First-fit from free list of matching or slightly larger blocks.
        // Zero reused blocks so retail Win32 C++ constructors that omit zero-init on fresh
        // startup heap pages never read stale bytes from an earlier freed allocation.
        auto it = req <= kSmallMax ? free_by_size_.end() : free_by_size_.lower_bound(req);
        if (it != free_by_size_.end() && it->first <= req * 2U + 64U) {
            const GuestAddr payload = it->second;
            const std::size_t cap = it->first;
            free_by_size_.erase(it);
            write_header(payload, static_cast<std::uint32_t>(cap), true);
            clear(payload, cap);
            return payload;
        }

        // Large allocations (> 1 MiB) get their own dedicated arena region.
        const std::size_t total = req + kHeaderSize;
        if (total > kChunkSize / 2U) {
            const GuestAddr base = arena_.alloc_region(total);
            if (base == 0U) return 0U;
            const GuestAddr payload = base + kHeaderSize;
            write_header(payload, static_cast<std::uint32_t>(req), true);
            if (zero_init) {
                std::memset(arena_.guest_ptr(payload), 0, size);
            }
            return payload;
        }

        // Bump allocate from current 4 MiB slab.
        if (slab_rem_ < total) {
            const GuestAddr slab = arena_.alloc_region(kChunkSize);
            if (slab == 0U) return 0U;
            slab_cur_ = slab;
            fill_pages(slab, kChunkSize);
            slab_rem_ = kChunkSize;
        }
        const GuestAddr payload = slab_cur_ + kHeaderSize;
        slab_cur_ += static_cast<GuestAddr>(total);
        slab_rem_ -= total;
        write_header(payload, static_cast<std::uint32_t>(req), true);
        if (zero_init) {
            std::memset(arena_.guest_ptr(payload), 0, size);
        }
        return payload;
    }

    void free(GuestAddr payload) {
        if (payload < GuestArena::kNullGuardEnd + kHeaderSize) return;
        std::lock_guard<std::mutex> lock(mu_);
        const Header h = read_header(payload);
        if (h.magic != kHeaderMagic || h.in_use == 0U) return;
        write_header(payload, h.capacity, false);
        if (h.capacity <= kSmallMax) {
            small_free_[h.capacity / 16U].push_back(payload);
        } else {
            free_by_size_.emplace(h.capacity, payload);
            if (h.capacity >= kReturned) clear(payload, h.capacity);  // its pages go back to the system
        }
    }

    GuestAddr realloc(GuestAddr payload, std::size_t new_size) {
        if (payload == 0U) return alloc(new_size, false);
        if (new_size == 0U) {
            free(payload);
            return 0U;
        }
        std::size_t old_cap = 0U;
        {
            std::lock_guard<std::mutex> lock(mu_);
            const Header h = read_header(payload);
            if (h.magic != kHeaderMagic || h.in_use == 0U) return 0U;
            old_cap = h.capacity;
            if (new_size <= old_cap) {
                return payload;
            }
        }
        const GuestAddr next = alloc(new_size, false);
        if (next == 0U) return 0U;
        std::memcpy(arena_.guest_ptr(next), arena_.guest_ptr(payload), std::min(old_cap, new_size));
        free(payload);
        return next;
    }

    [[nodiscard]] std::size_t usable_size(GuestAddr payload) const {
        if (payload < GuestArena::kNullGuardEnd + kHeaderSize) return 0U;
        const Header h = read_header(payload);
        return h.magic == kHeaderMagic ? h.capacity : 0U;
    }

    GuestAddr alloc_cstr(const std::string& s) {
        const GuestAddr p = alloc(s.size() + 1U, false);
        if (p != 0U) {
            std::memcpy(arena_.guest_ptr(p), s.c_str(), s.size() + 1U);
        }
        return p;
    }

    GuestAddr alloc_wstr(const std::u16string& s) {
        const GuestAddr p = alloc((s.size() + 1U) * 2U, false);
        if (p != 0U) {
            std::memcpy(arena_.guest_ptr(p), s.c_str(), (s.size() + 1U) * 2U);
        }
        return p;
    }

private:
    struct Header {
        std::uint32_t magic = 0U;
        std::uint32_t capacity = 0U;
        std::uint32_t in_use = 0U;
        std::uint32_t reserved = 0U;
    };
    static_assert(sizeof(Header) == kHeaderSize);

    void write_header(GuestAddr payload, std::uint32_t cap, bool in_use) {
        const Header h{kHeaderMagic, cap, in_use ? 1U : 0U, 0U};
        arena_.write<Header>(payload - kHeaderSize, h);
    }

    [[nodiscard]] Header read_header(GuestAddr payload) const {
        return arena_.read<Header>(payload - kHeaderSize);
    }

    static constexpr std::size_t kReturned = 1U << 20U;

    // Whole pages of a large block are given back instead: they read as zero when they are used again.
    void clear(GuestAddr payload, std::size_t size) {
        auto* const p = static_cast<std::uint8_t*>(static_cast<void*>(arena_.guest_ptr(payload)));
#ifndef _WIN32
        if (size >= kReturned) {
            static const std::uintptr_t page = static_cast<std::uintptr_t>(::sysconf(_SC_PAGESIZE));
            const auto at = reinterpret_cast<std::uintptr_t>(p);
            const std::uintptr_t first = (at + page - 1U) / page * page, last = (at + size) / page * page;
            if (::madvise(reinterpret_cast<void*>(first), last - first, MADV_DONTNEED) == 0) {
                std::memset(p, 0, first - at);
                std::memset(reinterpret_cast<void*>(last), 0, at + size - last);
                return;
            }
        }
#endif
        std::memset(p, 0, size);
    }

    // All pages at once cost half as much as one after the other when they are first written.
    void fill_pages(GuestAddr start, std::size_t size) {
#ifndef _WIN32
        constexpr int kPopulateWrite = 23;  // MADV_POPULATE_WRITE; older kernels refuse it, which does no harm
        (void)::madvise(static_cast<void*>(arena_.guest_ptr(start)), size, kPopulateWrite);
#else
        (void)start;
        (void)size;
#endif
    }

    // Small blocks: one list per size, oldest first. A game listener that removes itself frees the list
    // node that the loop around it reads next (0x54eca6), so a freed block keeps its contents for a while.
    static constexpr std::size_t kSmallMax = 1024U;
    static constexpr std::size_t held_back(std::size_t size) noexcept { return size <= 64U ? 4096U : 256U; }

    GuestArena& arena_;
    std::mutex mu_;
    std::array<std::deque<GuestAddr>, kSmallMax / 16U + 1U> small_free_;
    GuestAddr slab_cur_ = 0U;
    std::size_t slab_rem_ = 0U;
    std::multimap<std::size_t, GuestAddr> free_by_size_;
};

}  // namespace obs::recomp
