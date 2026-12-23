// Win32 `CRITICAL_SECTION` kept in the 24 guest bytes the game reserves for it, as Windows does. An
// uncontended enter or leave is one atomic operation: Squirrel and the file code take these locks
// millions of times while the game starts.

#pragma once

#include <array>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>

#include "obs/recomp/guest_arena.h"

namespace obs::recomp {

class GuestCriticalSection {
public:
    static constexpr std::size_t kSize = 24U;

    GuestCriticalSection(GuestArena& arena, GuestAddr va) noexcept
        : words_(arena.guest_ptr<std::uint32_t>(va)), va_(va) {}

    // Also for `DeleteCriticalSection`.
    void reset() const noexcept {
        if (words_ != nullptr) std::memset(words_, 0, kSize);
    }

    [[nodiscard]] bool try_enter() const noexcept {
        if (words_ == nullptr) return true;
        const std::uint32_t me = thread_id();
        if (__atomic_load_n(&words_[kOwner], __ATOMIC_RELAXED) == me) {
            ++words_[kDepth];
            return true;
        }
        std::uint32_t free_owner = 0U;
        if (!__atomic_compare_exchange_n(&words_[kOwner], &free_owner, me, false, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED)) {
            return false;
        }
        words_[kDepth] = 1U;
        return true;
    }

    // Returns without the lock once `stopping()` is true: a thread that was stopped may still own it.
    template <typename Stopping>
    void enter(const Stopping& stopping) const {
        if (try_enter()) return;
        Bucket& b = bucket();
        __atomic_fetch_add(&words_[kWaiters], 1U, __ATOMIC_SEQ_CST);
        {
            std::unique_lock<std::mutex> lock(b.mu);
            while (!try_enter() && !stopping()) b.cv.wait_for(lock, std::chrono::milliseconds(50));
        }
        __atomic_fetch_sub(&words_[kWaiters], 1U, __ATOMIC_SEQ_CST);
    }

    // Does nothing on a thread that does not own the lock.
    void leave() const {
        if (words_ == nullptr || __atomic_load_n(&words_[kOwner], __ATOMIC_RELAXED) != thread_id()) return;
        if (--words_[kDepth] != 0U) return;
        __atomic_store_n(&words_[kOwner], 0U, __ATOMIC_SEQ_CST);
        if (__atomic_load_n(&words_[kWaiters], __ATOMIC_SEQ_CST) == 0U) return;
        Bucket& b = bucket();
        // A waiter holds `mu` from its last failed try until it sleeps, so it cannot miss this.
        { const std::lock_guard<std::mutex> lock(b.mu); }
        b.cv.notify_all();
    }

private:
    enum : std::size_t { kOwner = 1, kDepth = 2, kWaiters = 3 };

    struct Bucket {
        std::mutex mu;
        std::condition_variable cv;
    };

    [[nodiscard]] static std::uint32_t thread_id() noexcept {
        static std::uint32_t next = 0U;
        thread_local const std::uint32_t id = __atomic_add_fetch(&next, 1U, __ATOMIC_RELAXED);
        return id;
    }

    [[nodiscard]] Bucket& bucket() const {
        static std::array<Bucket, 64> buckets;
        return buckets[(va_ >> 3U) % buckets.size()];
    }

    std::uint32_t* words_;
    GuestAddr va_;
};

}  // namespace obs::recomp
