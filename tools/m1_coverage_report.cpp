// M1 live coverage meter for DRM-free GOG BattleBrothers.exe, msvcp140.dll, and vcruntime140.dll.
// Runs PDB-less PE32 function discovery + LLVM IR lifting in batches and reports lifted coverage %
// plus every remaining unsupported mnemonic ranked by frequency.

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

#include "discover32.h"
#include "lift32.h"
#include "obs/recomp/pe32_image.h"

namespace {

bool read_file(const std::string& path, std::vector<std::uint8_t>& out) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return false;
    const auto sz = f.tellg();
    if (sz <= 0) return false;
    out.resize(static_cast<std::size_t>(sz));
    f.seekg(0);
    return static_cast<bool>(f.read(reinterpret_cast<char*>(out.data()), sz));
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "Usage: %s <pe32_path> [pe32_path...]\n", argv[0]);
        return 1;
    }
    for (int argi = 1; argi < argc; ++argi) {
        const std::string path = argv[argi];
        std::vector<std::uint8_t> raw;
        if (!read_file(path, raw)) {
            std::fprintf(stderr, "ERROR: cannot read %s\n", path.c_str());
            return 1;
        }
        obs::recomp::Pe32Image img;
        std::string err;
        if (!obs::recomp::parse_pe32(raw.data(), raw.size(), img, &err) ||
            !obs::recomp::validate_unencrypted_pe32(raw.data(), raw.size(), img, &err)) {
            std::fprintf(stderr, "ERROR: %s: %s\n", path.c_str(), err.c_str());
            return 2;
        }
        std::vector<std::uint8_t> mapped;
        if (!obs::recomp::map_pe32_image(raw.data(), raw.size(), img, img.image_base, mapped, &err)) {
            std::fprintf(stderr, "ERROR: map %s: %s\n", path.c_str(), err.c_str());
            return 1;
        }
        auto [tlo, thi] = obs::recomp::text_range32(img, img.image_base);
        obs::recomp::ImageView32 view(mapped.data(), img.image_base, mapped.size(), tlo, thi);
        const auto entries = obs::recomp::collect_function_entries32(view, img, img.image_base);

        obs::recomp::ImageInfo32 info{};
        info.base = img.image_base;
        info.iat_begin = img.image_base + img.dirs[12].rva;
        info.iat_end = info.iat_begin + img.dirs[12].size;

        obs::recomp::Pe32Translator tr(info);
        obs::recomp::Discoverer32 disc(view);
        std::size_t batch_count = 0;
        for (const std::uint32_t va : entries) {
            const auto fn = disc.discover(va, entries);
            (void)tr.lift(fn);
            if (++batch_count >= 512U) {
                tr.discard();
                batch_count = 0;
            }
        }
        tr.discard();

        const auto& rep = tr.report();
        const double pct = rep.attempted ? (100.0 * static_cast<double>(rep.lifted) / static_cast<double>(rep.attempted)) : 0.0;
        std::printf("=== %s ===\n", path.c_str());
        std::printf("  discovered=%zu | lifted=%zu / %zu (%.2f%%) | traps=%zu | lift_time=%.1f ms\n",
                    entries.size(), rep.lifted, rep.attempted, pct, rep.traps, tr.total_lift_ms());
        if (!rep.unsupported.empty()) {
            std::vector<std::pair<std::size_t, std::string>> items;
            for (const auto& [k, v] : rep.unsupported) items.emplace_back(v, k);
            std::sort(items.begin(), items.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
            std::printf("  unsupported reasons (%zu unique):\n", items.size());
            for (std::size_t i = 0; i < items.size() && i < 25U; ++i) {
                std::printf("    %5zu  %s\n", items[i].first, items[i].second.c_str());
            }
        }
    }
    return 0;
}
