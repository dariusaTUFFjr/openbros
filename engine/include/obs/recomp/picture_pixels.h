// What the game does with the pixels of a picture after decoding it (0x532340): one thread did this byte by byte
// while the game waited for its textures. The results are the same to the last bit.

#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace obs::recomp::native_image {

inline constexpr std::uint32_t kPremultiply = 0x01U;  // colour times opacity
inline constexpr std::uint32_t kFillClear = 0x02U;    // colour of the surroundings into transparent pixels
inline constexpr std::uint32_t kFlip = 0x10U;         // bottom row first

namespace detail {

struct ColourSum {
    std::uint32_t r = 0U, g = 0U, b = 0U, count = 0U;

    void add(const std::uint32_t* row, std::uint32_t from, std::uint32_t to) noexcept {
        for (std::uint32_t x = from; x < to; ++x) {
            const std::uint32_t p = row[x];
            const std::uint32_t solid = (p >> 24U) > 0x10U ? 1U : 0U;
            const std::uint32_t mask = 0U - solid;
            r += p & 0xFFU & mask;
            g += (p >> 8U) & 0xFFU & mask;
            b += (p >> 16U) & 0xFFU & mask;
            count += solid;
        }
    }
    [[nodiscard]] std::uint32_t mean() const noexcept {
        return count == 0U ? 0U : (r / count) | (g / count) << 8U | (b / count) << 16U;
    }
};

}  // namespace detail

// RGBA pixels, one 32-bit word each. Squares of 16 pixels that contain transparent ones give them their mean
// colour. A square without any colour takes it from the squares around, and gives it to the next ones too.
inline void fill_clear_pixels(std::uint32_t* px, std::uint32_t width, std::uint32_t height) noexcept {
    constexpr std::uint32_t kSide = 16U;
    for (std::uint32_t y = 0U; y + kSide <= height; y += kSide) {
        for (std::uint32_t x = 0U; x + kSide <= width; x += kSide) {
            std::uint32_t clear = 0U;
            for (std::uint32_t j = y; j < y + kSide; ++j) {
                const std::uint32_t* const row = px + std::size_t{j} * width;
                for (std::uint32_t i = x; i < x + kSide; ++i) clear |= (row[i] >> 24U) == 0U ? 1U : 0U;
            }
            if (clear == 0U) continue;
            detail::ColourSum sum;
            for (std::uint32_t j = y; j < y + kSide; ++j) sum.add(px + std::size_t{j} * width, x, x + kSide);
            std::uint32_t right = x + kSide;
            std::uint32_t bottom = y + kSide;
            if (sum.count == 0U) {
                right = std::min(width, x + 2U * kSide);
                bottom = std::min(height, y + 2U * kSide);
                const std::uint32_t left = x < kSide ? 0U : x - kSide;
                for (std::uint32_t j = y < kSide ? 0U : y - kSide; j < bottom; ++j) {
                    sum.add(px + std::size_t{j} * width, left, right);
                }
            }
            const std::uint32_t colour = sum.mean();
            for (std::uint32_t j = y; j < bottom; ++j) {
                std::uint32_t* const row = px + std::size_t{j} * width;
                for (std::uint32_t i = x; i < right; ++i) row[i] = (row[i] >> 24U) == 0U ? colour : row[i];
            }
        }
    }
}

inline void premultiply(std::uint32_t* px, std::size_t count) noexcept {
    for (std::size_t i = 0U; i < count; ++i) {
        const std::uint32_t p = px[i];
        const std::uint32_t a = p >> 24U;
        const std::uint32_t rb = (((p & 0x00FF00FFU) * a + 0x00800080U) >> 8U) & 0x00FF00FFU;
        const std::uint32_t g = (((p >> 8U) & 0xFFU) * a + 0x80U) & 0xFF00U;
        px[i] = (a << 24U) | g | rb;
    }
}

inline void prepare_pixels(std::uint32_t* px, std::uint32_t width, std::uint32_t height, std::uint32_t flags) noexcept {
    if ((flags & kFlip) != 0U) {
        for (std::uint32_t y = 0U; y < height / 2U; ++y) {
            std::swap_ranges(px + std::size_t{y} * width, px + std::size_t{y + 1U} * width,
                             px + std::size_t{height - 1U - y} * width);
        }
    }
    if ((flags & kFillClear) != 0U) fill_clear_pixels(px, width, height);
    if ((flags & kPremultiply) != 0U) premultiply(px, std::size_t{width} * height);
}

}  // namespace obs::recomp::native_image
