// 0x559a00 lets every object on a piece of the map draw itself. They lie all over the memory: with the whole world map
// in view most of its time is waiting for one after the other. This asks for all of a piece first, so that they arrive
// at the same time, and then runs the original as it is.

#pragma once

#include <array>
#include <atomic>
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

inline std::atomic<GuestFn> g_original{nullptr};

// void Piece::draw(Renderer* [esp+4], const Rect* [esp+8]), `this` in ecx. +0x18 is the list of its objects, whose
// nodes are next, previous, unused, object; +0x20 is the place it covers: least x, most x, least y, most y.
inline void draw_piece(CpuState* s) {
    const native_sprite_quad::detail::Memory m(*s);
    const GuestAddr piece = s->gpr[1];
    const GuestAddr seen = m.get(s->gpr[4] + 8U);
    const auto place = m.get<std::array<float, 4>>(piece + 0x20U);
    const auto view = m.get<std::array<float, 4>>(seen);
    if (!(place[0] > view[1] || place[1] > view[0] || place[2] > view[3] || place[3] > view[2])) {
        std::array<GuestAddr, 256> objects;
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
            if (const GuestAddr tile = m.get(objects[i] + 0x3CU); tile != 0U) m.prefetch(tile + 0x10U);
            objects[things++] = sprite;
        }
        for (std::size_t i = 0U; i < things; ++i) {
            m.prefetch(m.get(objects[i]));
            m.prefetch(m.get(objects[i]) + 0x30U);
        }
    }
    g_original.load(std::memory_order_relaxed)(s);
}

}  // namespace detail

// Call after the translated code is loaded. Does nothing if other code is at the functions' places.
inline bool install(Runtime& rt, GuestArena& arena) {
    using namespace detail;
    using native_sprite_quad::detail::code_hash;
    if (!arena.is_committed(kDrawPiece, kDrawPieceEnd - kDrawPiece) || !arena.is_committed(kDrawThing, kDrawThingEnd - kDrawThing) ||
        code_hash(arena, kDrawPiece, kDrawPieceEnd) != 0xAD7AFE048FBA31E0ULL || code_hash(arena, kDrawThing, kDrawThingEnd) != 0x40B4E209B0A7C86CULL) {
        return false;
    }
    const GuestFn original = rt.find(kDrawPiece);
    if (original == nullptr || original == &draw_piece) return original != nullptr;
    g_original.store(original, std::memory_order_release);
    rt.replace(kDrawPiece, &draw_piece);
    return true;
}

}  // namespace obs::recomp::native_map_walk
