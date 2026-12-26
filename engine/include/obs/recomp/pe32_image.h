// PE32 (32-bit x86) image parser, IAT/Export/.reloc seed extractor, and DRM/SteamStub validator.
//
// Adapted from OpenWSE2's PE32+ reader (`pe_image.h`) for 32-bit `BattleBrothers.exe`,
// `msvcp140.dll`, and `vcruntime140.dll`. Every offset is strictly bounds-checked.
//
// DRM Policy: OpenBros only translates unencrypted DRM-free PE32 binaries (such as the GOG release).
// `validate_unencrypted()` fails fast with a clear diagnostic if a `.bind` SteamStub section,
// out-of-`.text` entry point, or high-entropy encrypted `.text` section (>= 7.5 bits/byte) is detected.

#pragma once

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace obs::recomp {

struct Pe32Section {
    std::string name;
    std::uint32_t virtual_address = 0;
    std::uint32_t virtual_size = 0;
    std::uint32_t raw_offset = 0;
    std::uint32_t raw_size = 0;
    std::uint32_t characteristics = 0;
};

struct Pe32ImportEntry {
    std::string dll;
    std::string name;        // empty when imported by ordinal
    std::uint16_t ordinal = 0;
    bool by_ordinal = false;
    std::uint32_t iat_rva = 0;
};

struct Pe32ExportEntry {
    std::string name;
    std::uint32_t ordinal = 0;
    std::uint32_t rva = 0;
};

struct Pe32DataDir {
    std::uint32_t rva = 0;
    std::uint32_t size = 0;
};

struct Pe32Image {
    std::uint16_t machine = 0;
    std::uint16_t characteristics = 0;
    std::uint16_t dll_characteristics = 0;
    std::uint8_t linker_major = 0;
    std::uint8_t linker_minor = 0;
    std::uint32_t image_base = 0;
    std::uint32_t size_of_image = 0;
    std::uint32_t size_of_headers = 0;
    std::uint32_t entry_rva = 0;
    std::array<Pe32DataDir, 16> dirs{};
    std::vector<Pe32Section> sections;
    std::vector<Pe32ImportEntry> imports;
    std::vector<Pe32ExportEntry> exports;
    // Candidate code entry/target RVAs extracted from `.reloc` HIGHLOW fixups pointing into `.text`.
    std::vector<std::uint32_t> reloc_text_targets;

    [[nodiscard]] bool is_large_address_aware() const noexcept {
        return (characteristics & 0x0020U) != 0U;
    }

    [[nodiscard]] const Pe32Section* find_section(const char* name) const noexcept {
        for (const auto& s : sections) {
            if (s.name == name) {
                return &s;
            }
        }
        return nullptr;
    }

    [[nodiscard]] const std::uint8_t* file_ptr(const std::uint8_t* file, std::size_t file_size,
                                               std::uint32_t rva, std::size_t n) const noexcept {
        if (rva < size_of_headers && static_cast<std::uint64_t>(rva) + n <= file_size) {
            return file + rva;
        }
        for (const auto& s : sections) {
            if (rva >= s.virtual_address && rva - s.virtual_address < s.raw_size) {
                const std::uint64_t off =
                    static_cast<std::uint64_t>(s.raw_offset) + (rva - s.virtual_address);
                const std::uint64_t avail = s.raw_size - (rva - s.virtual_address);
                if (n <= avail && off + n <= file_size) {
                    return file + off;
                }
                return nullptr;
            }
        }
        return nullptr;
    }
};

namespace pe32_detail {

inline bool rd16(const std::uint8_t* f, std::size_t n, std::size_t off, std::uint16_t& v) noexcept {
    if (off + 2U > n) return false;
    std::memcpy(&v, f + off, 2U);
    return true;
}

inline bool rd32(const std::uint8_t* f, std::size_t n, std::size_t off, std::uint32_t& v) noexcept {
    if (off + 4U > n) return false;
    std::memcpy(&v, f + off, 4U);
    return true;
}

inline std::string read_cstr_at(const std::uint8_t* f, std::size_t n, const Pe32Image& img,
                                std::uint32_t rva, std::size_t max_len = 512U) {
    std::string out;
    for (std::size_t i = 0; i < max_len; ++i) {
        const auto* p = img.file_ptr(f, n, rva + static_cast<std::uint32_t>(i), 1U);
        if (p == nullptr || *p == 0U) {
            break;
        }
        out.push_back(static_cast<char>(*p));
    }
    return out;
}

inline double shannon_entropy(const std::uint8_t* bytes, std::size_t len) noexcept {
    if (bytes == nullptr || len == 0U) {
        return 0.0;
    }
    std::array<std::size_t, 256> hist{};
    for (std::size_t i = 0; i < len; ++i) {
        ++hist[bytes[i]];
    }
    double h = 0.0;
    const double inv = 1.0 / static_cast<double>(len);
    for (const std::size_t count : hist) {
        if (count == 0U) continue;
        const double p = static_cast<double>(count) * inv;
        h -= p * std::log2(p);
    }
    return h;
}

}  // namespace pe32_detail

inline bool parse_pe32(const std::uint8_t* f, std::size_t n, Pe32Image& out,
                       std::string* error = nullptr) {
    using namespace pe32_detail;
    out = Pe32Image{};
    const auto fail = [&](const char* msg) {
        if (error != nullptr) *error = msg;
        return false;
    };

    std::uint16_t mz = 0;
    std::uint32_t pe_off = 0;
    if (f == nullptr || !rd16(f, n, 0, mz) || mz != 0x5A4DU || !rd32(f, n, 0x3C, pe_off)) {
        return fail("not an MZ executable");
    }

    std::uint32_t sig = 0;
    std::uint16_t nsec = 0;
    std::uint16_t opt_size = 0;
    if (!rd32(f, n, pe_off, sig) || sig != 0x00004550U ||
        !rd16(f, n, pe_off + 4U, out.machine) || !rd16(f, n, pe_off + 6U, nsec) ||
        !rd16(f, n, pe_off + 20U, opt_size) || !rd16(f, n, pe_off + 22U, out.characteristics)) {
        return fail("truncated PE COFF header");
    }
    if (out.machine != 0x014CU) {
        return fail("not an x86-32 (IMAGE_FILE_MACHINE_I386) image");
    }

    const std::size_t opt = static_cast<std::size_t>(pe_off) + 24U;
    std::uint16_t magic = 0;
    std::uint32_t ndirs = 0;
    if (opt_size < 96U || opt + opt_size > n || !rd16(f, n, opt, magic) || magic != 0x010BU) {
        return fail("not a PE32 optional header (magic 0x10B)");
    }
    out.linker_major = f[opt + 2U];
    out.linker_minor = f[opt + 3U];
    if (!rd32(f, n, opt + 16U, out.entry_rva) || !rd32(f, n, opt + 28U, out.image_base) ||
        !rd32(f, n, opt + 56U, out.size_of_image) || !rd32(f, n, opt + 60U, out.size_of_headers) ||
        !rd16(f, n, opt + 70U, out.dll_characteristics) || !rd32(f, n, opt + 92U, ndirs)) {
        return fail("truncated PE32 optional header fields");
    }

    const std::uint32_t max_dirs = std::min<std::uint32_t>(ndirs, 16U);
    for (std::uint32_t i = 0; i < max_dirs; ++i) {
        const std::size_t off = opt + 96U + static_cast<std::size_t>(i) * 8U;
        if (off + 8U > opt + opt_size) break;
        (void)rd32(f, n, off, out.dirs[i].rva);
        (void)rd32(f, n, off + 4U, out.dirs[i].size);
    }

    const std::size_t sec0 = opt + opt_size;
    for (std::uint16_t i = 0; i < nsec; ++i) {
        const std::size_t s = sec0 + static_cast<std::size_t>(i) * 40U;
        if (s + 40U > n) {
            return fail("truncated section table");
        }
        Pe32Section sec{};
        char nm[9] = {};
        std::memcpy(nm, f + s, 8U);
        sec.name = nm;
        (void)rd32(f, n, s + 8U, sec.virtual_size);
        (void)rd32(f, n, s + 12U, sec.virtual_address);
        (void)rd32(f, n, s + 16U, sec.raw_size);
        (void)rd32(f, n, s + 20U, sec.raw_offset);
        (void)rd32(f, n, s + 36U, sec.characteristics);
        if (static_cast<std::uint64_t>(sec.raw_offset) + sec.raw_size > n) {
            return fail("section raw range exceeds file size");
        }
        out.sections.push_back(std::move(sec));
    }

    // Parse IAT (DataDirectory[1]).
    const auto imp_dir = out.dirs[1];
    if (imp_dir.rva != 0U && imp_dir.size >= 20U) {
        for (std::uint32_t desc_off = 0; desc_off + 20U <= imp_dir.size; desc_off += 20U) {
            const auto* d = out.file_ptr(f, n, imp_dir.rva + desc_off, 20U);
            if (d == nullptr) break;
            std::uint32_t ilt = 0, name_rva = 0, iat = 0;
            std::memcpy(&ilt, d + 0, 4U);
            std::memcpy(&name_rva, d + 12, 4U);
            std::memcpy(&iat, d + 16, 4U);
            if (ilt == 0U && name_rva == 0U && iat == 0U) break;
            const std::string dll = read_cstr_at(f, n, out, name_rva);
            const std::uint32_t lookup_rva = ilt != 0U ? ilt : iat;
            for (std::uint32_t idx = 0; idx < 65536U && out.imports.size() < 20000U; ++idx) {
                const auto* tp = out.file_ptr(f, n, lookup_rva + idx * 4U, 4U);
                if (tp == nullptr) break;
                std::uint32_t thunk = 0;
                std::memcpy(&thunk, tp, 4U);
                if (thunk == 0U) break;
                Pe32ImportEntry entry{};
                entry.dll = dll;
                entry.iat_rva = iat + idx * 4U;
                if ((thunk & 0x80000000U) != 0U) {
                    entry.by_ordinal = true;
                    entry.ordinal = static_cast<std::uint16_t>(thunk & 0xFFFFU);
                } else {
                    entry.name = read_cstr_at(f, n, out, thunk + 2U);
                }
                out.imports.push_back(std::move(entry));
            }
        }
    }

    // Parse Exports (DataDirectory[0]).
    const auto exp_dir = out.dirs[0];
    if (exp_dir.rva != 0U && exp_dir.size >= 40U) {
        const auto* e = out.file_ptr(f, n, exp_dir.rva, 40U);
        if (e != nullptr) {
            std::uint32_t ord_base = 0, nfuncs = 0, nnames = 0, af = 0, an = 0, ao = 0;
            std::memcpy(&ord_base, e + 16, 4U);
            std::memcpy(&nfuncs, e + 20, 4U);
            std::memcpy(&nnames, e + 24, 4U);
            std::memcpy(&af, e + 28, 4U);
            std::memcpy(&an, e + 32, 4U);
            std::memcpy(&ao, e + 36, 4U);
            for (std::uint32_t i = 0; i < nnames && i < 65536U; ++i) {
                const auto* nr = out.file_ptr(f, n, an + i * 4U, 4U);
                const auto* oi = out.file_ptr(f, n, ao + i * 2U, 2U);
                if (nr == nullptr || oi == nullptr) break;
                std::uint32_t name_rva = 0;
                std::uint16_t ord_idx = 0;
                std::memcpy(&name_rva, nr, 4U);
                std::memcpy(&ord_idx, oi, 2U);
                if (ord_idx >= nfuncs) continue;
                const auto* fp = out.file_ptr(f, n, af + static_cast<std::uint32_t>(ord_idx) * 4U, 4U);
                if (fp == nullptr) continue;
                std::uint32_t fn_rva = 0;
                std::memcpy(&fn_rva, fp, 4U);
                out.exports.push_back({read_cstr_at(f, n, out, name_rva), ord_base + ord_idx, fn_rva});
            }
        }
    }

    // Extract `.reloc` HIGHLOW pointers targeting `.text` (PDB-less CFG seeds).
    const auto rel_dir = out.dirs[5];
    const Pe32Section* text_sec = out.find_section(".text");
    if (rel_dir.rva != 0U && rel_dir.size >= 8U && text_sec != nullptr) {
        const std::uint32_t text_lo = out.image_base + text_sec->virtual_address;
        const std::uint32_t text_hi =
            text_lo + std::max(text_sec->virtual_size, text_sec->raw_size);
        std::uint32_t pos = 0;
        while (pos + 8U <= rel_dir.size) {
            const auto* hdr = out.file_ptr(f, n, rel_dir.rva + pos, 8U);
            if (hdr == nullptr) break;
            std::uint32_t page = 0, block_sz = 0;
            std::memcpy(&page, hdr, 4U);
            std::memcpy(&block_sz, hdr + 4, 4U);
            if (block_sz < 8U || block_sz > rel_dir.size - pos) break;
            const std::uint32_t count = (block_sz - 8U) / 2U;
            for (std::uint32_t i = 0; i < count; ++i) {
                const auto* ep = out.file_ptr(f, n, rel_dir.rva + pos + 8U + i * 2U, 2U);
                if (ep == nullptr) break;
                std::uint16_t raw_entry = 0;
                std::memcpy(&raw_entry, ep, 2U);
                if ((raw_entry >> 12U) == 3U) {  // IMAGE_REL_BASED_HIGHLOW
                    const std::uint32_t fix_rva = page + (raw_entry & 0x0FFFU);
                    const auto* vp = out.file_ptr(f, n, fix_rva, 4U);
                    if (vp != nullptr) {
                        std::uint32_t target_va = 0;
                        std::memcpy(&target_va, vp, 4U);
                        if (target_va >= text_lo && target_va < text_hi) {
                            out.reloc_text_targets.push_back(target_va - out.image_base);
                        }
                    }
                }
            }
            pos += block_sz;
        }
    }

    return true;
}

// FNV-1a 64: tells one build of a game file from another (not a security check).
[[nodiscard]] inline std::uint64_t content_hash64(const std::uint8_t* data, std::size_t n) noexcept {
    std::uint64_t h = 0xCBF29CE484222325ULL;
    for (std::size_t i = 0; i < n; ++i) h = (h ^ data[i]) * 0x100000001B3ULL;
    return h;
}

// Rejects SteamStub-wrapped (`.bind`) or encrypted `.text` binaries with an actionable message.
inline bool validate_unencrypted_pe32(const std::uint8_t* f, std::size_t n, const Pe32Image& img,
                                      std::string* error = nullptr) {
    if (img.find_section(".bind") != nullptr) {
        if (error != nullptr) {
            *error =
                "this is the Steam copy: its program is locked with copy protection (SteamStub, `.bind` section). "
                "OpenBros does not remove copy protection and needs the DRM-free GOG version.";
        }
        return false;
    }
    const Pe32Section* text = img.find_section(".text");
    if (text == nullptr || text->raw_size == 0U ||
        static_cast<std::uint64_t>(text->raw_offset) + text->raw_size > n) {
        if (error != nullptr) {
            *error = "PE32 image has no valid file-backed `.text` code section";
        }
        return false;
    }
    // A packer's stub runs from outside `.text`.
    if (img.entry_rva != 0U &&
        (img.entry_rva < text->virtual_address ||
         img.entry_rva - text->virtual_address >= std::max(text->virtual_size, text->raw_size))) {
        if (error != nullptr) {
            *error = "Entry point is outside `.text` (packed or protected executable). "
                     "Supply an unencrypted DRM-free GOG BattleBrothers.exe.";
        }
        return false;
    }
    const double h = pe32_detail::shannon_entropy(f + text->raw_offset, text->raw_size);
    if (h >= 7.5) {
        if (error != nullptr) {
            *error =
                "Encrypted or packed `.text` section detected (entropy >= 7.5 bits/byte). "
                "Supply an unencrypted DRM-free GOG BattleBrothers.exe.";
        }
        return false;
    }
    return true;
}

// Maps a PE32 file into a contiguous `size_of_image` byte buffer at `target_base`,
// applying `.reloc` HIGHLOW deltas when `target_base != img.image_base`.
inline bool map_pe32_image(const std::uint8_t* file, std::size_t file_size, const Pe32Image& img,
                           std::uint32_t target_base, std::vector<std::uint8_t>& out_mapped,
                           std::string* error = nullptr) {
    // Damaged header: the game needs a few MiB.
    if (img.size_of_image == 0U || img.size_of_image > (256U << 20U) || file == nullptr) {
        if (error != nullptr) *error = "invalid PE32 image for mapping";
        return false;
    }
    out_mapped.assign(img.size_of_image, 0U);
    const std::size_t hdr_copy = std::min<std::size_t>(
        img.size_of_headers, std::min<std::size_t>(file_size, img.size_of_image));
    std::memcpy(out_mapped.data(), file, hdr_copy);

    for (const auto& s : img.sections) {
        if (s.raw_size == 0U) continue;
        if (static_cast<std::uint64_t>(s.virtual_address) + s.raw_size > out_mapped.size() ||
            static_cast<std::uint64_t>(s.raw_offset) + s.raw_size > file_size) {
            if (error != nullptr) *error = "section exceeds mapped PE32 image bounds";
            return false;
        }
        std::memcpy(out_mapped.data() + s.virtual_address, file + s.raw_offset, s.raw_size);
    }

    if (target_base != img.image_base) {
        const auto rel_dir = img.dirs[5];
        if (rel_dir.rva == 0U || rel_dir.size < 8U) {
            if (error != nullptr) *error = "image needs rebasing but has no .reloc directory";
            return false;
        }
        const std::uint32_t delta = target_base - img.image_base;
        std::uint32_t pos = 0U;
        while (pos + 8U <= rel_dir.size) {
            // Never run an image that is only partly relocated.
            if (static_cast<std::uint64_t>(rel_dir.rva) + pos + 8U > out_mapped.size()) {
                if (error != nullptr) *error = "relocation table exceeds the image";
                return false;
            }
            std::uint32_t page = 0U, bsz = 0U;
            std::memcpy(&page, out_mapped.data() + rel_dir.rva + pos, 4U);
            std::memcpy(&bsz, out_mapped.data() + rel_dir.rva + pos + 4U, 4U);
            if (bsz == 0U) break;  // padding after the last block
            if (bsz < 8U || bsz > rel_dir.size - pos ||
                static_cast<std::uint64_t>(rel_dir.rva) + pos + bsz > out_mapped.size()) {
                if (error != nullptr) *error = "damaged relocation block";
                return false;
            }
            const std::uint32_t count = (bsz - 8U) / 2U;
            for (std::uint32_t i = 0; i < count; ++i) {
                std::uint16_t entry = 0U;
                std::memcpy(&entry, out_mapped.data() + rel_dir.rva + pos + 8U + i * 2U, 2U);
                if ((entry >> 12U) == 3U) {  // IMAGE_REL_BASED_HIGHLOW
                    const std::uint32_t fix_rva = page + (entry & 0x0FFFU);
                    if (static_cast<std::uint64_t>(fix_rva) + 4U <= out_mapped.size()) {
                        std::uint32_t val = 0U;
                        std::memcpy(&val, out_mapped.data() + fix_rva, 4U);
                        val += delta;
                        std::memcpy(out_mapped.data() + fix_rva, &val, 4U);
                    }
                }
            }
            pos += bsz;
        }
    }
    return true;
}

}  // namespace obs::recomp
