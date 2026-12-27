// Native version of the search for a file in one of the game's archives (`zip_find_entry` of PhysFS). At the start
// the game looks for thousands of files in every archive, and the original calls `strncmp` for each step.
// Only packages prepared with translator version 6 or later call it: older ones keep their own.

#pragma once

#include <atomic>
#include <cstdint>
#include <cstring>

#include "obs/recomp/game_versions.h"
#include "obs/recomp/guest_arena.h"
#include "obs/recomp/runtime.h"

namespace obs::recomp::native_archive {

namespace detail {

inline constexpr GuestAddr kFindEntry = kFindArchiveEntry;
inline constexpr GuestAddr kSetError = 0x004280C0U;      // cdecl: void setError(const char*)
inline constexpr GuestAddr kNotFoundText = 0x00612D28U;  // "File not found"
inline constexpr GuestAddr kAfterSetError = 0x0042EC34U;
inline constexpr std::uint32_t kEntrySize = 48U;

inline std::atomic<GuestFn> g_set_error{nullptr};

// ZIPentry* find_entry(ZIPinfo* info [edx], const char* path, int* is_folder), the caller removes the arguments.
// The entries are sorted by name. A path that is only the beginning of a name, up to a '/', is a folder.
inline void find_entry(CpuState* s) {
    char* const base = reinterpret_cast<char*>(static_cast<std::uintptr_t>(s->arena_base));
    const auto word = [base](GuestAddr at) {
        std::uint32_t v = 0U;
        std::memcpy(&v, base + at, 4U);
        return v;
    };
    const auto finish = [&](std::uint32_t result) {
        s->gpr[0] = result;
        s->eip = word(s->gpr[4]);
        s->gpr[4] += 4U;
    };
    const GuestAddr info = s->gpr[2];
    const char* const path = base + word(s->gpr[4] + 4U);
    const GuestAddr is_folder = word(s->gpr[4] + 8U);
    const std::size_t length = std::strlen(path);
    const GuestAddr entries = word(info + 8U);
    std::int32_t low = 0;
    std::int32_t high = static_cast<std::int32_t>(word(info + 4U) & 0xFFFFU) - 1;
    while (low <= high) {
        const std::int32_t middle = low + (high - low) / 2;
        const GuestAddr entry = entries + static_cast<std::uint32_t>(middle) * kEntrySize;
        const char* const name = base + word(entry);
        const int order = std::strncmp(path, name, length);
        if (order < 0) {
            high = middle - 1;
        } else if (order > 0) {
            low = middle + 1;
        } else {
            const char next = name[length];
            if (is_folder != 0U) {
                const std::uint32_t folder = next == '/' ? 1U : 0U;
                std::memcpy(base + is_folder, &folder, 4U);
                if (folder != 0U) return finish(0U);
            }
            if (next == '\0') return finish(entry);
            if (static_cast<signed char>(next) > '/') {
                high = middle - 1;
            } else {
                low = middle + 1;
            }
        }
    }
    if (is_folder != 0U) std::memset(base + is_folder, 0, 4U);
    s->gpr[4] -= 8U;
    const GuestAddr call[2] = {kAfterSetError, kNotFoundText};
    std::memcpy(base + s->gpr[4], call, sizeof(call));
    const GuestAddr slot = s->gpr[4];
    g_set_error.load(std::memory_order_acquire)(s);
    if (s->eip != kAfterSetError && s->hooks->bad_return(s, kAfterSetError, slot) == 0U) return;
    s->gpr[4] += 4U;
    finish(0U);
}

}  // namespace detail

// Call after the translated code is loaded. Does nothing if the function is not at its known place.
inline bool install(Runtime& rt, GuestArena& arena) {
    using namespace detail;
    static constexpr std::uint8_t kStart[21] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x0C, 0x8B, 0x42, 0x08, 0x53, 0x56,
                                                0x89, 0x45, 0xF4, 0x8B, 0x45, 0x08, 0x57, 0x8D, 0x70, 0x01};
    static constexpr std::uint8_t kError[10] = {0x68, 0x28, 0x2D, 0x61, 0x00, 0xE8, 0x8C, 0x94, 0xFF, 0xFF};
    static constexpr std::uint8_t kEntry[11] = {0x8D, 0x04, 0x76, 0x5F, 0xC1, 0xE0, 0x04, 0x03, 0x45, 0xF4, 0x5E};
    if (!arena.is_committed(kFindEntry, 0x100U)) return false;
    if (std::memcmp(arena.guest_ptr(kFindEntry), kStart, sizeof(kStart)) != 0 ||
        std::memcmp(arena.guest_ptr(kAfterSetError - 10U), kError, sizeof(kError)) != 0 ||
        std::memcmp(arena.guest_ptr(0x0042ECB1U), kEntry, sizeof(kEntry)) != 0) {
        return false;
    }
    const GuestFn set_error = rt.find(kSetError);
    if (set_error == nullptr || rt.find(kFindEntry) == nullptr) return false;
    g_set_error.store(set_error, std::memory_order_release);
    rt.replace(kFindEntry, &find_entry);
    return true;
}

}  // namespace obs::recomp::native_archive
