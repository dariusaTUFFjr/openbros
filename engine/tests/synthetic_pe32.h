// A small made-up 32-bit Windows program for tests.

#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace obs::test {

inline void put16(std::vector<std::uint8_t>& buf, std::size_t off, std::uint16_t v) {
    std::memcpy(buf.data() + off, &v, 2U);
}
inline void put32(std::vector<std::uint8_t>& buf, std::size_t off, std::uint32_t v) {
    std::memcpy(buf.data() + off, &v, 4U);
}

// Builds a minimal valid synthetic PE32 image with `.text` and `.reloc` (optionally adding `.bind`
// or high-entropy `.text` to test SteamStub rejection).
inline std::vector<std::uint8_t> make_synthetic_pe32(bool add_bind_section, bool high_entropy_text) {
    const std::uint16_t nsec = add_bind_section ? 3U : 2U;
    std::vector<std::uint8_t> img(0x1400U, 0U);
    put16(img, 0x00, 0x5A4DU);        // "MZ"
    put32(img, 0x3C, 0x80U);          // e_lfanew
    put32(img, 0x80, 0x00004550U);    // "PE\0\0"
    put16(img, 0x84, 0x014CU);        // IMAGE_FILE_MACHINE_I386
    put16(img, 0x86, nsec);
    put16(img, 0x94, 0xE0U);          // SizeOfOptionalHeader (224 bytes for PE32)
    put16(img, 0x96, 0x0122U);        // EXECUTABLE | 32BIT | LARGEADDRESSAWARE

    const std::size_t opt = 0x98U;
    put16(img, opt + 0, 0x010BU);     // PE32 magic
    img[opt + 2] = 14U;               // Linker 14.0 (MSVC v140)
    put32(img, opt + 16, 0x1000U);    // EntryPoint RVA
    put32(img, opt + 28, 0x00400000U);
    put32(img, opt + 56, 0x4000U);    // SizeOfImage
    put32(img, opt + 60, 0x400U);     // SizeOfHeaders
    put32(img, opt + 92, 16U);        // NumberOfRvaAndSizes
    // DataDirectory[5] = BASERELOC at RVA 0x2000, size 12
    put32(img, opt + 96 + 5 * 8, 0x2000U);
    put32(img, opt + 96 + 5 * 8 + 4, 12U);

    const std::size_t sec0 = opt + 0xE0U;
    // Section 0: .text (VA=0x1000, Raw=0x400, Size=0x400)
    std::memcpy(img.data() + sec0, ".text", 5U);
    put32(img, sec0 + 8, 0x400U);
    put32(img, sec0 + 12, 0x1000U);
    put32(img, sec0 + 16, 0x400U);
    put32(img, sec0 + 20, 0x400U);
    put32(img, sec0 + 36, 0x60000020U);

    // Put a synthetic absolute VA pointer `0x00401040` at `.text+0x10` (RVA 0x1010) for .reloc test.
    if (high_entropy_text) {
        std::uint32_t s = 0x12345678U;
        for (std::size_t i = 0; i < 0x400U; ++i) {
            s = s * 1664525U + 1013904223U;
            img[0x400U + i] = static_cast<std::uint8_t>(s >> 24U);
        }
    } else {
        std::memset(img.data() + 0x400U, 0x90, 0x400U);  // NOP sled (low entropy)
        img[0x400U] = 0xC3U;                              // ret
        put32(img, 0x410U, 0x00401040U);
    }

    // Section 1: .reloc (VA=0x2000, Raw=0x800, Size=0x400)
    const std::size_t sec1 = sec0 + 40U;
    std::memcpy(img.data() + sec1, ".reloc", 6U);
    put32(img, sec1 + 8, 0x400U);
    put32(img, sec1 + 12, 0x2000U);
    put32(img, sec1 + 16, 0x400U);
    put32(img, sec1 + 20, 0x800U);
    put32(img, sec1 + 36, 0x42000040U);
    // Relocation block: PageRVA=0x1000, Size=12, 1 HIGHLOW entry at offset 0x010 (0x3010)
    put32(img, 0x800U, 0x1000U);
    put32(img, 0x804U, 12U);
    put16(img, 0x808U, 0x3010U);

    if (add_bind_section) {
        const std::size_t sec2 = sec1 + 40U;
        std::memcpy(img.data() + sec2, ".bind", 5U);
        put32(img, sec2 + 8, 0x400U);
        put32(img, sec2 + 12, 0x3000U);
        put32(img, sec2 + 16, 0x400U);
        put32(img, sec2 + 20, 0xC00U);
        put32(img, sec2 + 36, 0x60000000U);
    }
    return img;
}

}  // namespace obs::test
