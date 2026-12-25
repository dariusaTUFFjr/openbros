// 0x559a00 lets every object on a piece of the map draw itself. They lie all over the memory: with the whole world map
// in view most of its time is waiting for one after the other. This asks for all of a piece first, so that they arrive
// at the same time, and then runs the original as it is. 0x555200, which draws the ground, waits in the same way for
// every tile and for what kind of ground the tile has, and gets the same help.

#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

#include "obs/recomp/guest_arena.h"
#include "obs/recomp/native_sprite_quad.h"
#include "obs/recomp/runtime.h"

namespace obs::recomp::native_map_walk {

namespace detail {

inline constexpr GuestAddr kDrawPiece = 0x00559A00U;  // GOG 1.5.2.3; `install` looks whether it is there
inline constexpr GuestAddr kDrawPieceEnd = 0x00559B55U;
inline constexpr GuestAddr kDrawThing = 0x004E43B0U;  // how trees, stones and the like draw: one sprite each
inline constexpr GuestAddr kDrawThingEnd = 0x004E4435U;

inline constexpr GuestAddr kDrawGround = 0x00555200U;
inline constexpr GuestAddr kDrawGroundEnd = 0x00558815U;

inline std::atomic<GuestFn> g_original{nullptr};
inline std::atomic<GuestFn> g_ground{nullptr};

// The processor may drop a request for memory when it has many open, but not a read. Reads that do not depend on each
// other wait at the same time.
inline void keep(std::uint32_t read) noexcept { __asm__ volatile("" : : "r"(read)); }

// void Piece::draw(Renderer* [esp+4], const Rect* [esp+8]), `this` in ecx. +0x18 is the list of its objects, whose
// nodes are next, previous, unused, object; +0x20 is the place it covers: left, top, right, bottom.
inline void draw_piece(CpuState* s) {
    const native_sprite_quad::detail::Memory m(*s);
    const GuestAddr piece = s->gpr[1];
    const GuestAddr seen = m.get(s->gpr[4] + 8U);
    const auto place = m.get<std::array<float, 4>>(piece + 0x20U);
    const auto view = m.get<std::array<float, 4>>(seen);
    if (!(place[0] > view[1] || place[1] > view[0] || place[2] > view[3] || place[3] > view[2])) {
        std::array<GuestAddr, 256> objects;
        std::array<GuestAddr, 256> tiles;
        std::size_t count = 0U;
        const GuestAddr end = m.get(piece + 0x18U);
        for (GuestAddr node = m.get(end); node != end && count < objects.size(); node = m.get(node)) {
            objects[count] = m.get(node + 0x0CU);
            m.prefetch(objects[count]);
            m.prefetch(objects[count] + 0x3CU);
            ++count;
        }
        std::size_t things = 0U;
        for (std::size_t i = 0U; i < count; ++i) {
            // The original does not look at the sprite of a hidden object, which can have none.
            if ((m.get<std::uint8_t>(objects[i] + 0x30U) & 4U) == 0U || m.get(m.get(objects[i]) + 0x28U) != kDrawThing) continue;
            const GuestAddr sprite = m.get(objects[i] + 0x38U);
            if (sprite == 0U) continue;
            m.prefetch(sprite);
            m.prefetch(sprite + 0x40U);
            m.prefetch(sprite + 0x80U);
            tiles[things] = m.get(objects[i] + 0x3CU);
            if (tiles[things] != 0U) m.prefetch(tiles[things] + 0x10U);
            objects[things++] = sprite;
        }
        for (std::size_t i = 0U; i < things; ++i) {
            m.prefetch(m.get(objects[i]));
            m.prefetch(m.get(objects[i]) + 0x30U);
        }
        std::uint32_t read = 0U;
        for (std::size_t i = 0U; i < things; ++i) {
            if (tiles[i] != 0U) read += m.get(tiles[i] + 0x10U);
        }
        keep(read);
    }
    g_original.load(std::memory_order_relaxed)(s);
}

// The tiles that the original looks at, in its order: diagonal by diagonal from the bottom of the view to its top.
struct Tiles {
    std::int32_t first_column = 0, last_column = -1, first_row = 0, last_row = -1;
    GuestAddr columns = 0U;  // for each one 20 bytes: where it begins in its list of tiles, the list, more
};

[[nodiscard]] inline bool tiles_in_view(const native_sprite_quad::detail::Memory& m, GuestAddr ground, GuestAddr renderer,
                                        GuestAddr seen, Tiles* out) {
    const GuestAddr map = m.get(ground + 0x0CU);
    const GuestAddr camera = m.get(renderer + 0x64U);
    if (map == 0U || camera == 0U) return false;
    const auto view = m.get<std::array<float, 4>>(seen);  // left, right, top, bottom
    const float width = m.get<float>(ground + 0x20U) * 0.75F;
    const float height = m.get<float>(ground + 0x24U);
    const float raised = static_cast<float>(static_cast<std::int32_t>(m.get(camera + 0x58U))) * m.get<float>(ground + 0x34U) / height;
    const std::array<float, 4> edges{view[0] / width, view[1] / width, view[2] / height - raised, view[3] / height};
    for (const float edge : edges) {
        if (!(edge > -1.0e6F && edge < 1.0e6F)) return false;
    }
    const auto columns = static_cast<std::int32_t>(m.get(map + 0x10U));
    const auto rows = static_cast<std::int32_t>(m.get(map + 0x14U));
    out->first_column = std::max(0, static_cast<std::int32_t>(edges[0]) - 1);
    out->last_column = std::min(columns - 1, static_cast<std::int32_t>(edges[1]) + 1);
    out->first_row = std::max(0, static_cast<std::int32_t>(edges[2]) - 3);
    out->last_row = std::min(rows - 1, static_cast<std::int32_t>(edges[3]) + 1);
    out->columns = m.get(ground + (m.get<std::uint8_t>(camera + 0x73U) != 0U ? 0xACU : 0x88U));
    return out->columns != 0U;
}

template <typename Visit>
inline void each_tile(const native_sprite_quad::detail::Memory& m, const Tiles& t, Visit&& visit) {
    for (std::int32_t row = t.last_row; row >= t.first_row - t.last_column / 2; --row) {
        const std::int32_t first = std::max(t.first_column, 2 * (t.first_row - row));
        for (std::int32_t column = std::min(t.last_column, 2 * (t.last_row - row) + 1); column >= first; --column) {
            const GuestAddr at = t.columns + static_cast<std::uint32_t>(column) * 20U;
            visit(m.get(m.get(at + 4U) + (m.get(at) + static_cast<std::uint32_t>(row)) * 4U));
        }
    }
}

// void Ground::draw(Renderer* [esp+4], const Rect* [esp+8]), `this` in ecx. A tile has a picture at +4, if any, and at
// +0x18 its kind of ground, whose flags are at +0x10.
inline void draw_ground(CpuState* s) {
    const native_sprite_quad::detail::Memory m(*s);
    Tiles tiles;
    if (tiles_in_view(m, s->gpr[1], m.get(s->gpr[4] + 4U), m.get(s->gpr[4] + 8U), &tiles)) {
        // Each tile is asked for first, some places later what it points to, and that is read some places later again.
        constexpr std::size_t kLater = 16U;
        std::array<GuestAddr, kLater> asked{};
        std::array<GuestAddr, kLater> kinds{};
        std::size_t next = 0U;
        std::uint32_t read = 0U;
        const auto step = [&](GuestAddr tile) {
            if (tile != 0U) m.prefetch(tile);
            if (kinds[next] != 0U) read += m.get(kinds[next] + 0x10U);
            const GuestAddr before = asked[next];
            kinds[next] = before != 0U && m.get(before + 4U) != 0U ? m.get(before + 0x18U) : 0U;
            if (kinds[next] != 0U) m.prefetch(kinds[next] + 0x10U);
            asked[next] = tile;
            next = (next + 1U) % kLater;
        };
        each_tile(m, tiles, step);
        for (std::size_t i = 0U; i < 2U * kLater; ++i) step(0U);
        keep(read);
    }
    g_ground.load(std::memory_order_relaxed)(s);
}

}  // namespace detail

// Call after the translated code is loaded. Does nothing if other code is at the functions' places.
inline bool install(Runtime& rt, GuestArena& arena) {
    using namespace detail;
    using native_sprite_quad::detail::code_hash;
    if (!arena.is_committed(kDrawPiece, kDrawPieceEnd - kDrawPiece) || !arena.is_committed(kDrawThing, kDrawThingEnd - kDrawThing) ||
        !arena.is_committed(kDrawGround, kDrawGroundEnd - kDrawGround) ||
        code_hash(arena, kDrawPiece, kDrawPieceEnd) != 0xAD7AFE048FBA31E0ULL || code_hash(arena, kDrawThing, kDrawThingEnd) != 0x40B4E209B0A7C86CULL ||
        code_hash(arena, kDrawGround, kDrawGroundEnd) != 0xEB533A53DFFBD493ULL) {
        return false;
    }
    const GuestFn original = rt.find(kDrawPiece);
    const GuestFn ground = rt.find(kDrawGround);
    if (original == nullptr || ground == nullptr) return false;
    if (original == &draw_piece) return true;
    g_original.store(original, std::memory_order_release);
    g_ground.store(ground, std::memory_order_release);
    rt.replace(kDrawPiece, &draw_piece);
    rt.replace(kDrawGround, &draw_ground);
    return true;
}

}  // namespace obs::recomp::native_map_walk
