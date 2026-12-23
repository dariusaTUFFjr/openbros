// Native versions of the memory and string functions of `vcruntime140.dll`. The game calls them all
// the time, and their translated code pays x86 memory ordering on every 16 bytes it moves.

#pragma once

#include <atomic>
#include <cstdint>
#include <cstring>
#include <string_view>

#include "obs/recomp/runtime.h"

namespace obs::recomp::native_crt {

namespace detail {

// cdecl: [esp] is the return address, then the arguments.
struct Call {
    CpuState& s;
    char* base = reinterpret_cast<char*>(static_cast<std::uintptr_t>(s.arena_base));

    [[nodiscard]] std::uint32_t word(std::uint32_t index) const noexcept {
        std::uint32_t v = 0U;
        std::memcpy(&v, base + s.gpr[4] + index * 4U, 4U);
        return v;
    }
    [[nodiscard]] std::uint32_t arg(std::uint32_t index) const noexcept { return word(index + 1U); }
    [[nodiscard]] std::uint32_t guest(const void* p) const noexcept {
        return p == nullptr ? 0U : static_cast<std::uint32_t>(static_cast<const char*>(p) - base);
    }
    void ret(std::uint32_t eax) const noexcept {
        // Keeps x86's order between these plain accesses and the ones of the code around the call.
        std::atomic_thread_fence(std::memory_order_acq_rel);
        s.gpr[0] = eax;
        s.eip = word(0U);
        s.gpr[4] += 4U;
    }
};

// `memcpy` too: the original also copies overlapping blocks correctly.
inline void memmove_(CpuState* s) {
    const Call c{*s};
    std::atomic_thread_fence(std::memory_order_release);
    if (c.arg(2U) != 0U) std::memmove(c.base + c.arg(0U), c.base + c.arg(1U), c.arg(2U));
    c.ret(c.arg(0U));
}

inline void memset_(CpuState* s) {
    const Call c{*s};
    std::atomic_thread_fence(std::memory_order_release);
    if (c.arg(2U) != 0U) std::memset(c.base + c.arg(0U), static_cast<int>(c.arg(1U) & 0xFFU), c.arg(2U));
    c.ret(c.arg(0U));
}

inline void memcmp_(CpuState* s) {
    const Call c{*s};
    const int r = c.arg(2U) == 0U ? 0 : std::memcmp(c.base + c.arg(0U), c.base + c.arg(1U), c.arg(2U));
    c.ret(r == 0 ? 0U : (r < 0 ? 0xFFFFFFFFU : 1U));
}

inline void memchr_(CpuState* s) {
    const Call c{*s};
    c.ret(c.arg(2U) == 0U ? 0U : c.guest(std::memchr(c.base + c.arg(0U), static_cast<int>(c.arg(1U) & 0xFFU), c.arg(2U))));
}

inline void strchr_(CpuState* s) {
    const Call c{*s};
    c.ret(c.guest(std::strchr(c.base + c.arg(0U), static_cast<int>(c.arg(1U) & 0xFFU))));
}

inline void strrchr_(CpuState* s) {
    const Call c{*s};
    c.ret(c.guest(std::strrchr(c.base + c.arg(0U), static_cast<int>(c.arg(1U) & 0xFFU))));
}

inline void strstr_(CpuState* s) {
    const Call c{*s};
    c.ret(c.guest(std::strstr(c.base + c.arg(0U), c.base + c.arg(1U))));
}

}  // namespace detail

[[nodiscard]] inline GuestFn find(std::string_view export_name) noexcept {
    if (export_name == "memcpy" || export_name == "memmove") return &detail::memmove_;
    if (export_name == "memset") return &detail::memset_;
    if (export_name == "memcmp") return &detail::memcmp_;
    if (export_name == "memchr") return &detail::memchr_;
    if (export_name == "strchr") return &detail::strchr_;
    if (export_name == "strrchr") return &detail::strrchr_;
    if (export_name == "strstr") return &detail::strstr_;
    return nullptr;
}

// Call before the translated code is added: the first function registered for an address stays.
template <typename ExportMap>  // name -> guest VA
void install(Runtime& rt, const ExportMap& exports) {
    for (const auto& [name, va] : exports) {
        if (const GuestFn fn = find(name)) {
            const FnRow row{va, 0U, fn};
            rt.add_table(&row, 1U);
        }
    }
}

}  // namespace obs::recomp::native_crt
