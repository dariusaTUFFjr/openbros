// Native version of the game's PNG loader (`stbi_load_from_memory`). The game waits for its textures
// while one thread decodes them, and every large one is an 8-bit RGB or RGBA PNG.
//
// Only that kind is decoded here. For anything else, and for any damaged file, the original function
// runs instead, so its results and errors stay the same.

#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <utility>
#include <vector>

#include "obs/recomp/guest_arena.h"
#include "obs/recomp/guest_heap.h"
#include "obs/recomp/picture_cache.h"
#include "obs/recomp/picture_pixels.h"
#include "obs/recomp/runtime.h"

#if defined(OBS_HAS_ZLIB)
#include <zlib.h>
#endif

namespace obs::recomp::native_image {

struct Png {
    std::uint32_t width = 0U;
    std::uint32_t height = 0U;
    std::uint32_t channels = 0U;  // in the file: 3 or 4
    std::vector<std::pair<const std::uint8_t*, std::size_t>> data;  // the IDAT chunks
};

namespace detail {

inline std::uint32_t be32(const std::uint8_t* p) noexcept {
    return (std::uint32_t{p[0]} << 24U) | (std::uint32_t{p[1]} << 16U) | (std::uint32_t{p[2]} << 8U) | p[3];
}

inline std::uint8_t paeth(int a, int b, int c) noexcept {
    const int p = a + b - c;
    const int pa = std::abs(p - a);
    const int pb = std::abs(p - b);
    const int pc = std::abs(p - c);
    if (pa <= pb && pa <= pc) return static_cast<std::uint8_t>(a);
    return static_cast<std::uint8_t>(pb <= pc ? b : c);
}

// Undoes one row's filter in place. `up` is the finished row above, null for the first.
template <std::size_t N>
bool unfilter(std::uint8_t type, std::uint8_t* row, const std::uint8_t* up, std::size_t bytes) noexcept {
    const auto add = [](std::uint8_t& v, unsigned x) { v = static_cast<std::uint8_t>(v + x); };
    switch (type) {
        case 0U: return true;
        case 1U:
            for (std::size_t i = N; i < bytes; ++i) add(row[i], row[i - N]);
            return true;
        case 2U:
            if (up == nullptr) return true;
            for (std::size_t i = 0U; i < bytes; ++i) add(row[i], up[i]);
            return true;
        case 3U:
            for (std::size_t i = 0U; i < bytes; ++i) {
                const unsigned left = i >= N ? row[i - N] : 0U;
                add(row[i], (left + (up != nullptr ? up[i] : 0U)) >> 1U);
            }
            return true;
        case 4U:
            if (up == nullptr) return unfilter<N>(1U, row, nullptr, bytes);  // the predictor is `left`
            for (std::size_t i = 0U; i < N; ++i) add(row[i], up[i]);
            for (std::size_t i = N; i < bytes; ++i) add(row[i], paeth(row[i - N], up[i], up[i - N]));
            return true;
        default: return false;
    }
}

}  // namespace detail

// False for every file that `decode` does not handle.
[[nodiscard]] inline bool parse(const std::uint8_t* p, std::size_t size, Png& out) {
    static constexpr std::uint8_t kSignature[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    if (size < 33U || std::memcmp(p, kSignature, 8U) != 0) return false;
    if (detail::be32(p + 8U) != 13U || std::memcmp(p + 12U, "IHDR", 4U) != 0) return false;
    out.width = detail::be32(p + 16U);
    out.height = detail::be32(p + 20U);
    const std::uint8_t colour = p[25];
    if (p[24] != 8U || (colour != 2U && colour != 6U) || p[26] != 0U || p[27] != 0U || p[28] != 0U) return false;
    out.channels = colour == 6U ? 4U : 3U;
    if (out.width == 0U || out.height == 0U || out.width > 0x8000U || out.height > 0x8000U ||
        std::uint64_t{out.width} * out.height * 4U > 0x30000000U) {
        return false;
    }
    out.data.clear();
    for (std::size_t at = 33U; size - at >= 12U;) {
        const std::size_t length = detail::be32(p + at);
        const std::uint8_t* const type = p + at + 4U;
        if (length > size - at - 12U) return false;
        if (std::memcmp(type, "IEND", 4U) == 0) return !out.data.empty();
        if (std::memcmp(type, "IDAT", 4U) == 0) {
            out.data.emplace_back(type + 4U, length);
        } else if (std::memcmp(type, "tRNS", 4U) == 0 || ((type[0] & 0x20U) == 0U && std::memcmp(type, "PLTE", 4U) != 0)) {
            return false;
        }
        at += length + 12U;
    }
    return false;
}

#if defined(OBS_HAS_ZLIB)

// Writes `width * height * out_channels` bytes. `out_channels` is the file's, or 4 for an RGB file.
[[nodiscard]] inline bool decode(const Png& png, std::uint8_t* out, std::uint32_t out_channels) {
    const std::size_t bytes = std::size_t{png.width} * png.channels;
    const bool expand = out_channels != png.channels;
    z_stream zs{};
    if (inflateInit(&zs) != Z_OK) return false;
    const std::unique_ptr<z_stream, int (*)(z_streamp)> guard(&zs, &inflateEnd);

    std::size_t next = 0U;
    const auto inflate_to = [&](std::uint8_t* dst, std::size_t n) {
        zs.next_out = dst;
        zs.avail_out = static_cast<uInt>(n);
        while (zs.avail_out != 0U) {
            if (zs.avail_in == 0U && next < png.data.size()) {
                zs.next_in = const_cast<Bytef*>(png.data[next].first);
                zs.avail_in = static_cast<uInt>(png.data[next++].second);
                continue;
            }
            const int rc = inflate(&zs, Z_NO_FLUSH);
            if (rc == Z_STREAM_END) return zs.avail_out == 0U;
            if (rc != Z_OK) return false;
        }
        return true;
    };

    // One row and its filter byte at a time, so that the row is still in the cache when it is unfiltered.
    std::vector<std::uint8_t> rows((bytes + 1U) * 2U);
    std::uint8_t* row = rows.data();
    std::uint8_t* above = rows.data() + bytes + 1U;
    for (std::uint32_t y = 0U; y < png.height; ++y) {
        if (!inflate_to(row, bytes + 1U)) return false;
        const std::uint8_t* const up = y != 0U ? above + 1U : nullptr;
        if (!(png.channels == 4U ? detail::unfilter<4U>(row[0], row + 1U, up, bytes)
                                 : detail::unfilter<3U>(row[0], row + 1U, up, bytes))) {
            return false;
        }
        if (expand) {
            for (std::uint32_t x = 0U; x < png.width; ++x) {
                std::memcpy(out + x * 4U, row + 1U + x * 3U, 3U);
                out[x * 4U + 3U] = 255U;
            }
        } else {
            std::memcpy(out, row + 1U, bytes);
        }
        out += std::size_t{png.width} * out_channels;
        std::swap(row, above);
    }
    return true;
}

namespace detail {

inline std::atomic<GuestFn> g_original{nullptr};
inline std::atomic<GuestHeap*> g_heap{nullptr};
inline std::atomic<GuestFn> g_load_picture{nullptr};
inline std::atomic<PictureCache*> g_cache{nullptr};
inline thread_local GuestAddr t_picture = 0U;  // the picture object that this thread loads

inline constexpr GuestAddr kLoadPicture = 0x00532340U;    // 1.5.1.8 and 1.5.2.3
inline constexpr GuestAddr kPictureDecoded = 0x00532534U;  // where it goes on after `stbi_load_from_memory`
inline constexpr std::uint32_t kPictureFlags = 0x48U;

// thiscall: reads and decodes a picture, then changes its pixels as its flags say. `load_from_memory` does that
// last part too and takes the flags away meanwhile, so that the game finds nothing left to do.
inline void load_picture(CpuState* s) {
    char* const flags = reinterpret_cast<char*>(static_cast<std::uintptr_t>(s->arena_base)) + s->gpr[1] + kPictureFlags;
    std::uint32_t before = 0U;
    std::memcpy(&before, flags, 4U);
    const GuestAddr outer = std::exchange(t_picture, s->gpr[1]);
    g_load_picture.load(std::memory_order_acquire)(s);
    t_picture = outer;
    // Only the three that were taken away: the upload changes others, which must stay as it left them.
    constexpr std::uint32_t kTaken = kPremultiply | kFillClear | kFlip;
    std::uint32_t now = 0U;
    std::memcpy(&now, flags, 4U);
    now = (now & ~kTaken) | (before & kTaken);
    std::memcpy(flags, &now, 4U);
}

// cdecl: stbi_uc* stbi_load_from_memory(const stbi_uc* buffer, int len, int* x, int* y, int* comp, int req_comp)
inline void load_from_memory(CpuState* s) {
    char* const base = reinterpret_cast<char*>(static_cast<std::uintptr_t>(s->arena_base));
    const auto word = [&](std::uint32_t i) {
        std::uint32_t v = 0U;
        std::memcpy(&v, base + s->gpr[4] + i * 4U, 4U);
        return v;
    };
    Png png;
    const std::uint32_t wanted = word(6U);
    if (word(1U) != 0U && word(2U) < 0x80000000U &&
        parse(reinterpret_cast<const std::uint8_t*>(base + word(1U)), word(2U), png) &&
        (wanted == 0U || wanted == 4U || wanted == png.channels)) {
        const std::uint32_t channels = wanted != 0U ? wanted : png.channels;
        GuestHeap& heap = *g_heap.load(std::memory_order_acquire);
        const std::size_t size = std::size_t{png.width} * png.height * channels;
        const GuestAddr pixels = heap.alloc(size, false);
        std::uint8_t* const out = reinterpret_cast<std::uint8_t*>(base + pixels);
        std::uint32_t flags = 0U;
        const bool prepare = t_picture != 0U && word(0U) == kPictureDecoded && channels == 4U;
        if (prepare) std::memcpy(&flags, base + t_picture + kPictureFlags, 4U);
        constexpr std::uint32_t kPrepared = kPremultiply | kFillClear | kFlip;
        PictureCache* const cache = g_cache.load(std::memory_order_acquire);
        std::string name;
        if (pixels != 0U && cache != nullptr && cache->wants(size)) {
            name = PictureCache::name_of(reinterpret_cast<const std::uint8_t*>(base + word(1U)), word(2U),
                                         (flags & kPrepared) | channels << 8U);
        }
        const bool kept = !name.empty() && cache->load(name, out, size);
        if (kept || (pixels != 0U && decode(png, out, channels))) {
            const std::uint32_t results[3] = {png.width, png.height, channels};
            for (std::uint32_t i = 0U; i < 3U; ++i) {
                if (word(3U + i) != 0U) std::memcpy(base + word(3U + i), &results[i], 4U);
            }
            if (prepare) {
                if (!kept) prepare_pixels(reinterpret_cast<std::uint32_t*>(base + pixels), png.width, png.height, flags);
                // The game may have changed other flags of it meanwhile.
                std::memcpy(&flags, base + t_picture + kPictureFlags, 4U);
                flags &= ~kPrepared;
                std::memcpy(base + t_picture + kPictureFlags, &flags, 4U);
            }
            if (!kept && !name.empty()) cache->keep(name, out, size);
            std::atomic_thread_fence(std::memory_order_acq_rel);
            s->gpr[0] = pixels;
            s->eip = word(0U);
            s->gpr[4] += 4U;
            return;
        }
        if (pixels != 0U) heap.free(pixels);
    }
    g_original.load(std::memory_order_acquire)(s);
}

}  // namespace detail

// Where unpacked pictures are kept from now on. Null for nowhere, which must be so before `cache` is destroyed.
inline void use_cache(PictureCache* cache) { detail::g_cache.store(cache, std::memory_order_release); }

// Call after the translated code is loaded. Does nothing if the function is not at its known place.
inline bool install(Runtime& rt, GuestArena& arena, GuestHeap& heap) {
    constexpr std::uint32_t kLoad = 0x005C4EA0U;  // 1.5.1.8 and 1.5.2.3
    static constexpr std::uint8_t kStart[10] = {0x55, 0x8B, 0xEC, 0x81, 0xEC, 0xB8, 0x00, 0x00, 0x00, 0xA1};
    static constexpr std::uint8_t kCall[5] = {0xE8, 0xC9, 0xFD, 0xFF, 0xFF};  // call 0x5c4cc0
    if (!arena.is_committed(kLoad, 0x70U)) return false;
    if (std::memcmp(arena.guest_ptr(kLoad), kStart, sizeof(kStart)) != 0 ||
        std::memcmp(arena.guest_ptr(kLoad + 0x52U), kCall, sizeof(kCall)) != 0) {
        return false;
    }
    const GuestFn original = rt.find(kLoad);
    if (original == nullptr || original == &detail::load_from_memory) return false;
    detail::g_original.store(original, std::memory_order_release);
    detail::g_heap.store(&heap, std::memory_order_release);
    rt.replace(kLoad, &detail::load_from_memory);

    static constexpr std::uint8_t kCallLoad[5] = {0xE8, 0x6C, 0x29, 0x09, 0x00};           // call 0x5c4ea0
    static constexpr std::uint8_t kTestFlip[8] = {0x8B, 0x43, 0x48, 0xC1, 0xE8, 0x04, 0xA8, 0x01};
    const GuestFn picture = rt.find(detail::kLoadPicture);
    if (picture != nullptr && picture != &detail::load_picture && arena.is_committed(detail::kLoadPicture, 0x800U) &&
        std::memcmp(arena.guest_ptr(detail::kPictureDecoded - 5U), kCallLoad, sizeof(kCallLoad)) == 0 &&
        std::memcmp(arena.guest_ptr(0x0053261EU), kTestFlip, sizeof(kTestFlip)) == 0) {
        detail::g_load_picture.store(picture, std::memory_order_release);
        rt.replace(detail::kLoadPicture, &detail::load_picture);
    }
    return true;
}

#else

inline bool install(Runtime&, GuestArena&, GuestHeap&) { return false; }

#endif

}  // namespace obs::recomp::native_image
