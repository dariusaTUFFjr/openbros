// The game sorts every sprite in view, in every frame: some 15000 of them on a world map that is zoomed all the way
// out. `std::sort` asks a function of the game for each comparison, which reads two far apart sprites. Here every
// sprite is read once and the comparisons are of plain numbers.
//
// Sprites may be equal, and what order those end up in decides which of them covers the other. So this takes the very
// steps of the game's `std::sort` (Visual C++ 2015), which put equal ones where it would.

#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

#include "obs/recomp/guest_arena.h"
#include "obs/recomp/runtime.h"

namespace obs::recomp::native_sprite_sort {

struct Sprite {
    std::uint64_t key = 0U;  // the greatest comes first
    std::uint32_t at = 0U;
};

// The last sorted list, and which of it is drawn next (see `native_sprite_quad.h`).
struct Drawn {
    std::vector<Sprite> sprites;
    std::size_t next = 0U;
};

[[nodiscard]] inline Drawn& drawn() noexcept {
    thread_local Drawn d;
    return d;
}

namespace detail {

[[nodiscard]] inline bool before(const Sprite& a, const Sprite& b) noexcept { return a.key > b.key; }

inline void order_three(Sprite& first, Sprite& middle, Sprite& last) noexcept {
    if (before(middle, first)) std::swap(middle, first);
    if (before(last, middle)) {
        std::swap(last, middle);
        if (before(middle, first)) std::swap(middle, first);
    }
}

inline void guess_median(Sprite* first, Sprite* middle, Sprite* last) noexcept {
    if (last - first > 40) {
        const std::ptrdiff_t step = (last - first + 1) / 8;
        order_three(first[0], first[step], first[2 * step]);
        order_three(middle[-step], middle[0], middle[step]);
        order_three(last[-2 * step], last[-step], last[0]);
        order_three(first[step], middle[0], last[-step]);
    } else {
        order_three(*first, *middle, *last);
    }
}

// Returns the part that is equal to the pivot, which is in its place then.
[[nodiscard]] inline std::pair<Sprite*, Sprite*> partition(Sprite* first, Sprite* last) noexcept {
    Sprite* middle = first + (last - first) / 2;
    guess_median(first, middle, last - 1);
    Sprite* from = middle;
    Sprite* to = middle + 1;
    while (first < from && from[-1].key == from->key) --from;
    while (to < last && to->key == from->key) ++to;
    Sprite* high = to;
    Sprite* low = from;
    for (;;) {
        for (; high < last; ++high) {
            if (before(*from, *high)) continue;
            if (before(*high, *from)) break;
            if (to++ != high) std::swap(to[-1], *high);
        }
        for (; first < low; --low) {
            if (before(low[-1], *from)) continue;
            if (before(*from, low[-1])) break;
            if (--from != low - 1) std::swap(*from, low[-1]);
        }
        if (low == first && high == last) return {from, to};
        if (low == first) {
            if (to != high) std::swap(*from, *to);
            ++to;
            std::swap(*from++, *high++);
        } else if (high == last) {
            if (--low != --from) std::swap(*low, *from);
            std::swap(*from, *--to);
        } else {
            std::swap(*high++, *--low);
        }
    }
}

inline void insert_each(Sprite* first, Sprite* last) noexcept {
    if (first == last) return;
    for (Sprite* next = first + 1; next != last; ++next) {
        const Sprite taken = *next;
        Sprite* place = next;
        if (before(taken, *first)) {
            for (; place != first; --place) *place = place[-1];
        } else {
            for (; before(taken, place[-1]); --place) *place = place[-1];
        }
        *place = taken;
    }
}

}  // namespace detail

// False if the original would go on with a heap sort, after too many unlucky partitions: the order is undefined then.
[[nodiscard]] inline bool sort(Sprite* first, Sprite* last, std::ptrdiff_t ideal) noexcept {
    while (last - first > 32) {
        if (ideal <= 0) return false;
        const auto [from, to] = detail::partition(first, last);
        ideal /= 2;
        ideal += ideal / 2;
        if (from - first < last - to) {
            if (!sort(first, from, ideal)) return false;
            first = to;
        } else {
            if (!sort(to, last, ideal)) return false;
            last = from;
        }
    }
    if (last - first > 1) detail::insert_each(first, last);
    return true;
}

namespace detail {

inline constexpr GuestAddr kSort = 0x004F6A80U;  // GOG 1.5.2.3; `install` looks whether it is there
// Three of the game's four orders: by one field, then by the first one. The fourth compares equal ones by yet
// others in a way that is no order.
inline constexpr GuestAddr kByLayer = 0x005765D0U;    // +0x0c, signed
inline constexpr GuestAddr kByTexture = 0x005765A0U;  // +0x10
inline constexpr GuestAddr kByShader = 0x00576600U;   // +0x30

inline std::atomic<GuestFn> g_original{nullptr};

// void sort(Sprite** first [ecx], Sprite** last [edx], int ideal, bool (**before)(Sprite*, Sprite*)), the caller
// removes the arguments.
inline void sort_sprites(CpuState* s) {
    char* const base = reinterpret_cast<char*>(static_cast<std::uintptr_t>(s->arena_base));
    const auto word = [base](GuestAddr at) {
        std::uint32_t v = 0U;
        std::memcpy(&v, base + at, 4U);
        return v;
    };
    const GuestAddr first = s->gpr[1];
    const GuestAddr last = s->gpr[2];
    const auto ideal = static_cast<std::int32_t>(word(s->gpr[4] + 4U));
    const GuestAddr order = word(word(s->gpr[4] + 8U));
    const std::uint32_t field = order == kByLayer ? 0x0CU : order == kByTexture ? 0x10U : order == kByShader ? 0x30U : 0U;
    if (field != 0U && last >= first) {
        std::vector<Sprite>& sprites = drawn().sprites;
        drawn().next = 0U;
        sprites.resize((last - first) / 4U);
        const std::uint32_t sign = order == kByLayer ? 0x80000000U : 0U;
        std::atomic_thread_fence(std::memory_order_acquire);
        for (std::size_t i = 0; i < sprites.size(); ++i) {
            if (i + 8U < sprites.size()) __builtin_prefetch(base + word(first + static_cast<std::uint32_t>(i + 8U) * 4U));
            const GuestAddr at = word(first + static_cast<std::uint32_t>(i) * 4U);
            sprites[i] = {(static_cast<std::uint64_t>(word(at + field) ^ sign) << 32U) | word(at), at};
        }
        if (sort(sprites.data(), sprites.data() + sprites.size(), ideal)) {
            for (std::size_t i = 0; i < sprites.size(); ++i) std::memcpy(base + first + i * 4U, &sprites[i].at, 4U);
            std::atomic_thread_fence(std::memory_order_release);
            s->eip = word(s->gpr[4]);
            s->gpr[4] += 4U;
            return;
        }
    }
    g_original.load(std::memory_order_acquire)(s);
}

}  // namespace detail

// Call after the translated code is loaded. Does nothing if the functions are not at their known places.
inline bool install(Runtime& rt, GuestArena& arena) {
    using namespace detail;
    static constexpr std::uint8_t kStart[21] = {0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF8, 0x83, 0xEC, 0x0C, 0x53, 0x56,
                                                0x8B, 0xDA, 0x8B, 0xC1, 0x8B, 0x4D, 0x0C, 0x8B, 0xF3, 0x2B};
    // mov eax,[ebp+8]; mov ecx,[ebp+12]; mov edx,[eax+field]; cmp edx,[ecx+field]; jg or ja
    const auto compares = [&](GuestAddr at, std::uint8_t field, std::uint8_t jump) {
        const std::uint8_t code[16] = {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x4D, 0x0C, 0x8B, 0x50, field, 0x3B, 0x51, field, jump};
        return arena.is_committed(at, 0x30U) && std::memcmp(arena.guest_ptr(at), code, sizeof(code)) == 0;
    };
    if (!arena.is_committed(kSort, 0x100U) || std::memcmp(arena.guest_ptr(kSort), kStart, sizeof(kStart)) != 0 ||
        !compares(kByLayer, 0x0CU, 0x7FU) || !compares(kByTexture, 0x10U, 0x77U) || !compares(kByShader, 0x30U, 0x77U)) {
        return false;
    }
    const GuestFn original = rt.find(kSort);
    if (original == nullptr || original == &sort_sprites) return original != nullptr;
    g_original.store(original, std::memory_order_release);
    rt.replace(kSort, &sort_sprites);
    return true;
}

}  // namespace obs::recomp::native_sprite_sort
