// Writes the four corners of a sprite into the game's vertex arrays: 0x529b60, which runs for every sprite in view in
// every frame. Most of its time went into waiting for the memory of the next sprite. They are drawn in the order that
// `native_sprite_sort.h` has just made, so this one asks for the sprites a few places ahead.
//
// Only what nearly all sprites are is done here. One that is turned, one that fades into another color and one that is
// dimmed by the height of the camera go to the translated original.

#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>

#include "obs/recomp/guest_arena.h"
#include "obs/recomp/native_sprite_sort.h"
#include "obs/recomp/runtime.h"

namespace obs::recomp::native_sprite_quad {

namespace detail {

inline constexpr GuestAddr kWriteQuad = 0x00529B60U;  // GOG 1.5.2.3; `install` looks whether it is there
inline constexpr GuestAddr kWriteQuadEnd = 0x0052A617U;
inline constexpr GuestAddr kRenderer = 0x00666A34U;  // +0xd8: how many textures a batch can have
inline constexpr std::uint32_t kFrameSize = 56U;     // of a brush: 4 places in the texture, 4 edges, more

inline std::atomic<GuestFn> g_original{nullptr};

class Memory {
public:
    explicit Memory(const CpuState& s) noexcept : base_(reinterpret_cast<char*>(static_cast<std::uintptr_t>(s.arena_base))) {}

    template <typename T = std::uint32_t>
    [[nodiscard]] T get(GuestAddr at) const noexcept {
        T v{};
        std::memcpy(&v, base_ + at, sizeof(T));
        return v;
    }
    template <typename T>
    void put(GuestAddr at, const T& v) const noexcept {
        std::memcpy(base_ + at, &v, sizeof(T));
    }
    // Writes `v` where the pointer at `cursor` points, and moves the pointer behind it.
    template <typename T>
    void append(GuestAddr cursor, const T& v) const noexcept {
        const auto at = get(cursor);
        put(at, v);
        put(cursor, at + static_cast<std::uint32_t>(sizeof(T)));
    }
    void prefetch(GuestAddr at) const noexcept { __builtin_prefetch(base_ + at); }

private:
    char* base_;
};

// The list that was sorted last is the one that is drawn next, mostly from its beginning to its end.
inline void prefetch_next(const Memory& m, GuestAddr item) {
    native_sprite_sort::Drawn& drawn = native_sprite_sort::drawn();
    const auto& list = drawn.sprites;
    if (drawn.next >= list.size() || list[drawn.next].at != item) {
        if (list.empty() || list[0].at != item) return;
        drawn.next = 0U;
    }
    const std::size_t at = drawn.next++;
    if (at + 12U < list.size()) {
        m.prefetch(list[at + 12U].at);
        m.prefetch(list[at + 12U].at + 0x30U);
    }
    if (at + 6U < list.size()) {
        const GuestAddr sprite = m.get(list[at + 6U].at + 0x34U);
        m.prefetch(sprite);
        m.prefetch(sprite + 0x40U);
        m.prefetch(sprite + 0x80U);
    }
}

// void Sprite::write(Batch* [esp+4], unused [esp+8]), `this` in ecx, removes its arguments.
inline void write_quad(CpuState* s) {
    const Memory m(*s);
    const GuestAddr sprite = s->gpr[1];
    const GuestAddr batch = m.get(s->gpr[4] + 4U);
    const auto flags = m.get(sprite + 0x98U);
    const auto flag = [flags](unsigned bit) { return ((flags >> bit) & 1U) != 0U; };
    const auto number = [&](std::uint32_t at) { return m.get<float>(sprite + at); };
    const GuestAddr item = m.get(sprite);
    prefetch_next(m, item);
    const GuestAddr textures = m.get(item + 0x30U);
    const GuestAddr view = m.get(textures + 0xB0U);

    if ((!flag(29U) && number(0x40U) != 0.0F) || (flags & 0x10100000U) == 0x00100000U) {
        return g_original.load(std::memory_order_relaxed)(s);
    }

    std::uint8_t level = 0x7FU;
    if (GuestAddr parent = m.get(sprite + 0x0CU); !flag(31U) && parent != 0U) {
        std::uint32_t sum = m.get<std::uint8_t>(sprite + 0x58U);
        for (;;) {
            sum += m.get(parent + 0x14U);
            const GuestAddr above = m.get(parent + 0x24U);
            if (above == 0U || (m.get<std::uint8_t>(parent + 0x30U) & 0x20U) == 0U) break;
            parent = above;
        }
        level = static_cast<std::uint8_t>(sum);
    }
    if (number(0x64U) != 0.0F && view != 0U &&
        static_cast<std::int32_t>(m.get(view + 0x58U)) > static_cast<std::int8_t>(level)) {
        return g_original.load(std::memory_order_relaxed)(s);
    }

    // The place of its texture among those of the batch, which it joins if it is new.
    std::uint8_t slot = 0U;
    if (const auto texture = m.get(item + 0x10U); texture != 0U) {
        const auto count = m.get(textures + 0x9CU);
        std::uint32_t i = 0U;
        while (i < count && m.get(textures + 0x7CU + i * 4U) != texture) ++i;
        if (i == count) {
            if (count >= m.get(m.get(kRenderer) + 0xD8U)) return g_original.load(std::memory_order_relaxed)(s);
            m.put(textures + 0x7CU + i * 4U, texture);
            m.put(textures + 0x9CU, count + 1U);
        }
        slot = static_cast<std::uint8_t>(i);
    }

    float x = number(0x10U);
    float y = number(0x14U);
    const float scale = number(0x2CU);
    if (!flag(30U)) {
        float up = number(0x48U) * scale;
        float along = number(0x44U) * scale;
        up *= number(0x38U);
        along *= number(0x38U);
        up += y;
        x += along;
        y = up + number(0x54U);
    }
    const bool mirrored_view = !flag(22U) && view != 0U && m.get<std::uint8_t>(view + 0x73U) != 0U;
    const bool mirrored = flag(10U) != (mirrored_view && !flag(23U));
    const bool upside_down = flag(11U);

    const GuestAddr frame = m.get(m.get(sprite + 4U) + 0x34U) + m.get(sprite + 0x68U) * kFrameSize;
    float left = m.get<float>(frame + 0x10U) * scale;
    float right = m.get<float>(frame + 0x14U) * scale;
    float top = m.get<float>(frame + 0x18U) * scale;
    float bottom = m.get<float>(frame + 0x1CU) * scale;
    if (mirrored) {
        float width = number(0x44U) + number(0x44U);
        width *= scale;
        width *= number(0x38U);
        x -= width;
        left = -left;
        right = -right;
    } else if (!upside_down) {
        left *= number(0x30U);
        right *= number(0x30U);
        top *= number(0x34U);
        bottom *= number(0x34U);
    }
    if (upside_down) {
        top = -top;
        bottom = -bottom;
    }
    left += x;
    right += x;
    top += y;
    bottom += y;

    m.append(batch, std::array<float, 12>{left, bottom, 0.0F, left, top, 0.0F, right, top, 0.0F, right, bottom, 0.0F});
    const auto four = [](auto v) { return std::array<decltype(v), 4>{v, v, v, v}; };
    m.append(batch + 0x0CU, four(m.get(sprite + 0x18U)));
    m.append(batch + 0x10U, four(m.get(sprite + 0x1CU)));
    m.append(batch + 0x34U, four(level));
    m.append(batch + 0x38U, four(static_cast<std::uint8_t>(flag(27U) ? 1U : 0U)));
    m.append(batch + 0x30U, four(m.get(sprite + 0x20U)));
    const auto place = m.get<std::array<std::uint32_t, 4>>(frame);  // left, right, top, bottom
    m.append(batch + 0x14U, std::array<std::uint32_t, 8>{place[0], place[3], place[0], place[2], place[1], place[2], place[1], place[3]});
    m.append(batch + 0x3CU, four(slot));
    m.append(batch + 0x28U, four(number(0x28U) * number(0x24U)));
    const auto corner = m.get(batch + 0x4CU);
    const auto index = [corner](std::uint32_t i) { return static_cast<std::uint16_t>(corner + i); };
    m.append(batch + 0x08U, std::array<std::uint16_t, 6>{index(0U), index(1U), index(2U), index(2U), index(3U), index(0U)});
    m.put(batch + 0x50U, m.get(batch + 0x50U) + 6U);
    m.put(batch + 0x4CU, corner + 4U);

    s->eip = m.get(s->gpr[4]);
    s->gpr[4] += 12U;
}

[[nodiscard]] inline std::uint64_t code_hash(const GuestArena& arena, GuestAddr from, GuestAddr to) {
    std::uint64_t h = 1469598103934665603ULL;
    for (GuestAddr at = from; at < to; ++at) h = (h ^ arena.read<std::uint8_t>(at)) * 1099511628211ULL;
    return h;
}

}  // namespace detail

// Call after the translated code is loaded. Does nothing if other code is at the function's place.
inline bool install(Runtime& rt, GuestArena& arena, std::uint64_t code = 0xF996734AB169B4DFULL) {
    using namespace detail;
    if (!arena.is_committed(kWriteQuad, kWriteQuadEnd - kWriteQuad) || code_hash(arena, kWriteQuad, kWriteQuadEnd) != code) return false;
    const GuestFn original = rt.find(kWriteQuad);
    if (original == nullptr || original == &write_quad) return original != nullptr;
    g_original.store(original, std::memory_order_release);
    rt.replace(kWriteQuad, &write_quad);
    return true;
}

}  // namespace obs::recomp::native_sprite_quad
