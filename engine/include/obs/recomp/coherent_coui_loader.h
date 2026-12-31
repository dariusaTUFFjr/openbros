// Battle Brothers `coui://` & Audio Archive Reader (`obs::recomp::CouiAssetArchive`).
//
// Reads virtual assets (`coui://ui/main.html`, `ui/screens.js`, CSS, fonts, PNG/JPG textures,
// and `sounds/*.wav` / `music/*.ogg`) directly out of Battle Brothers' loose `data/` files,
// enabled `data/*.zip` community mods (honoring `obs::platform::ModHideList`), and official
// `data_010.dat` .. `data_001.dat` ZIP archives in Battle Brothers' exact PhysFS mount priority.
//
// Supports both STORED (method 0) and DEFLATE-compressed (method 8, when `OBS_HAS_ZLIB` is
// enabled — always available on Android NDK via `-lz` and on Linux via `zlib1g-dev`).

#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "obs/platform/dir_cache.h"
#include "obs/platform/vfs.h"

#if defined(OBS_HAS_ZLIB)
#include <zlib.h>
#endif

namespace obs::recomp {

class CouiAssetArchive {
public:
    CouiAssetArchive() = default;

    // Scans `<install_dir>/data` and indexes all official `data_*.dat` archives and enabled
    // `data/*.zip` community mods (skipping any archive hidden in `hide_list`).
    bool mount(const std::filesystem::path& install_dir,
               const obs::platform::ModHideList* hide_list = nullptr) {
        std::lock_guard<std::mutex> lock(mu_);
        install_dir_ = install_dir;
        data_dir_ = install_dir / "data";
        archives_.clear();
        index_.clear();

        std::error_code ec;
        if (!std::filesystem::is_directory(data_dir_, ec) || ec) {
            return false;
        }

        // Collect official `.dat` archives and enabled `.zip` mods.
        std::vector<std::filesystem::path> dats;
        std::vector<std::filesystem::path> zips;
        for (const auto& entry : std::filesystem::directory_iterator(data_dir_, ec)) {
            if (ec) break;
            if (!entry.is_regular_file(ec) || ec) continue;
            const std::string fname = entry.path().filename().string();
            const std::string lower = obs::platform::ascii_lower(fname);
            if (hide_list != nullptr && hide_list->is_hidden_path("data/" + fname)) {
                continue;
            }
            if (lower.size() > 4U && lower.compare(lower.size() - 4U, 4U, ".dat") == 0) {
                dats.push_back(entry.path());
            } else if (lower.size() > 4U && lower.compare(lower.size() - 4U, 4U, ".zip") == 0) {
                zips.push_back(entry.path());
            }
        }

        // Mount priority (highest first): enabled `.zip` mods (reverse alpha) -> `data_010.dat` .. `data_001.dat`.
        auto rev_ci = [](const std::filesystem::path& a, const std::filesystem::path& b) {
            return obs::platform::windows_name_less(b.filename().string(), a.filename().string());
        };
        std::sort(zips.begin(), zips.end(), rev_ci);
        std::sort(dats.begin(), dats.end(), rev_ci);

        for (const auto& p : zips) index_archive_locked(p);
        for (const auto& p : dats) index_archive_locked(p);
        return true;
    }

    [[nodiscard]] std::size_t archive_count() const {
        std::lock_guard<std::mutex> lock(mu_);
        return archives_.size();
    }

    [[nodiscard]] std::size_t indexed_entry_count() const {
        std::lock_guard<std::mutex> lock(mu_);
        return index_.size();
    }

    // Normalizes a `coui://ui/main.html`, `/ui/main.html`, or `sounds\coins_01.wav` path.
    [[nodiscard]] static std::string normalize_virtual_path(std::string_view raw) {
        std::string_view sv = raw;
        if (sv.size() >= 7U && obs::platform::ascii_lower(sv.substr(0U, 7U)) == "coui://") {
            sv.remove_prefix(7U);
        }
        // Strip URL query string or fragment (`?v=123`, `#hash`).
        const std::size_t q = sv.find_first_of("?#");
        if (q != std::string_view::npos) {
            sv = sv.substr(0U, q);
        }
        std::string out;
        out.reserve(sv.size());
        for (char c : sv) {
            out.push_back(c == '\\' ? '/' : obs::platform::ascii_lower(c));
        }
        out.erase(std::unique(out.begin(), out.end(), [](char a, char b) { return a == '/' && b == '/'; }), out.end());
        while (!out.empty() && out.front() == '/') out.erase(out.begin());
        if (out.rfind("data/", 0) == 0) {
            out.erase(0U, 5U);
            while (!out.empty() && out.front() == '/') out.erase(out.begin());
        }
        return out;
    }

    // At most the first `want` bytes, and the size of all. 0: there is no such file, or only `read_asset` can tell.
    std::size_t read_start(std::string_view virtual_path, std::size_t want, std::vector<std::uint8_t>& out) const {
        return read_part(virtual_path, want, false, out);
    }

    // The same for the last `want` bytes. 0 also for a compressed file: its end cannot be read alone.
    std::size_t read_end(std::string_view virtual_path, std::size_t want, std::vector<std::uint8_t>& out) const {
        return read_part(virtual_path, want, true, out);
    }

    // Reads `virtual_path` into `out`. Checks loose files under `<install_dir>/data/` first,
    // then the mounted ZIP/`.dat` index. Thread-safe.
    bool read_asset(std::string_view virtual_path, std::vector<std::uint8_t>& out) const {
        out.clear();
        const std::string key = normalize_virtual_path(virtual_path);
        if (key.empty() || leaves_folder(key) || key.find(':') != std::string::npos) return false;

        std::filesystem::path loose_root;
        IndexedEntry loc{};
        std::filesystem::path archive_path;
        bool has_archive = false;
        {
            std::lock_guard<std::mutex> lock(mu_);
            loose_root = data_dir_;
            if (const auto it = index_.find(key); it != index_.end()) {
                loc = it->second;
                archive_path = archives_[loc.archive_idx];
                has_archive = true;
            }
        }

        // 1. Loose file override under `<install_dir>/data/<key>`.
        if (!loose_root.empty()) {
            std::error_code ec;
            const std::filesystem::path candidate = find_loose(loose_root, key);
            if (!candidate.empty() && std::filesystem::is_regular_file(candidate, ec) && !ec) {
                std::ifstream in(candidate, std::ios::binary | std::ios::ate);
                if (in.is_open()) {
                    const auto sz = in.tellg();
                    if (sz >= 0) {
                        out.resize(static_cast<std::size_t>(sz));
                        in.seekg(0, std::ios::beg);
                        if (sz == 0 || in.read(reinterpret_cast<char*>(out.data()), sz)) {
                            return true;
                        }
                        out.clear();
                    }
                }
            }
        }

        if (!has_archive) return false;
        return extract_entry(archive_path, loc, out);
    }

private:
    static constexpr std::uint32_t kMaxAssetBytes = 256U * 1024U * 1024U;

    std::size_t read_part(std::string_view virtual_path, std::size_t want, bool from_end, std::vector<std::uint8_t>& out) const {
        out.clear();
        const std::string key = normalize_virtual_path(virtual_path);
        IndexedEntry loc{};
        std::filesystem::path root, archive;
        {
            std::lock_guard<std::mutex> lock(mu_);
            const auto it = index_.find(key);
            if (it == index_.end()) return 0U;
            loc = it->second;
            archive = archives_[loc.archive_idx];
            root = data_dir_;
        }
        if (!root.empty() && !find_loose(root, key).empty()) return 0U;
        if (from_end && loc.method != 0U) return 0U;
        return extract_entry(archive, loc, out, want, from_end) ? loc.uncomp_size : 0U;
    }

    [[nodiscard]] static bool leaves_folder(const std::string& key) {
        return key == ".." || key.starts_with("../") || key.ends_with("/..") || key.find("/../") != std::string::npos;
    }

    // `key` is in lower case; the file may have any. Empty if there is none.
    [[nodiscard]] std::filesystem::path find_loose(const std::filesystem::path& root, const std::string& key) const {
        std::string dir = root.string();
        for (std::size_t at = 0U; at < key.size();) {
            const std::size_t end = std::min(key.find('/', at), key.size());
            const std::string name = loose_names_.find(dir, std::string_view(key).substr(at, end - at));
            if (name.empty()) return {};
            dir += '/' + name;
            at = end + 1U;
        }
        return dir;
    }

    struct IndexedEntry {
        std::uint32_t archive_idx = 0U;
        std::uint16_t method = 0U;
        std::uint32_t comp_size = 0U;
        std::uint32_t uncomp_size = 0U;
        std::uint32_t local_header_off = 0U;
    };

    static std::uint16_t rd16(const std::uint8_t* p) noexcept {
        return static_cast<std::uint16_t>(p[0]) |
               static_cast<std::uint16_t>(static_cast<std::uint16_t>(p[1]) << 8U);
    }

    static std::uint32_t rd32(const std::uint8_t* p) noexcept {
        return static_cast<std::uint32_t>(p[0]) |
               (static_cast<std::uint32_t>(p[1]) << 8U) |
               (static_cast<std::uint32_t>(p[2]) << 16U) |
               (static_cast<std::uint32_t>(p[3]) << 24U);
    }

    void index_archive_locked(const std::filesystem::path& path) {
        std::ifstream in(path, std::ios::binary | std::ios::ate);
        if (!in.is_open()) return;
        const auto file_size_pos = in.tellg();
        if (file_size_pos < 22) return;
        const std::uint64_t file_size = static_cast<std::uint64_t>(file_size_pos);

        // Locate End of Central Directory (PK\x05\x06) in the last 64 KiB + 22 bytes.
        const std::size_t tail_len = static_cast<std::size_t>(
            std::min<std::uint64_t>(file_size, 65557U));
        std::vector<std::uint8_t> tail(tail_len);
        in.seekg(static_cast<std::streamoff>(file_size - tail_len), std::ios::beg);
        if (!in.read(reinterpret_cast<char*>(tail.data()), static_cast<std::streamsize>(tail_len))) {
            return;
        }

        std::size_t eocd = std::string::npos;
        for (std::size_t p = tail_len - 22U;; --p) {
            if (rd32(tail.data() + p) == 0x06054B50U) {
                eocd = p;
                break;
            }
            if (p == 0U) break;
        }
        if (eocd == std::string::npos) return;

        const std::uint16_t entry_count = rd16(tail.data() + eocd + 10U);
        const std::uint32_t cd_size = rd32(tail.data() + eocd + 12U);
        const std::uint32_t cd_off = rd32(tail.data() + eocd + 16U);
        if (static_cast<std::uint64_t>(cd_off) + cd_size > file_size || cd_size > 128U * 1024U * 1024U) {
            return;
        }

        std::vector<std::uint8_t> cd(cd_size);
        in.seekg(static_cast<std::streamoff>(cd_off), std::ios::beg);
        if (!in.read(reinterpret_cast<char*>(cd.data()), static_cast<std::streamsize>(cd_size))) {
            return;
        }

        const std::uint32_t arch_idx = static_cast<std::uint32_t>(archives_.size());
        archives_.push_back(path);

        std::size_t cur = 0U;
        for (std::uint16_t i = 0U; i < entry_count && cur + 46U <= cd.size(); ++i) {
            const std::uint8_t* e = cd.data() + cur;
            if (rd32(e) != 0x02014B50U) break;
            const std::uint16_t method = rd16(e + 10U);
            const std::uint32_t comp_size = rd32(e + 20U);
            const std::uint32_t uncomp_size = rd32(e + 24U);
            const std::uint16_t name_len = rd16(e + 28U);
            const std::uint16_t extra_len = rd16(e + 30U);
            const std::uint16_t comment_len = rd16(e + 32U);
            const std::uint32_t local_off = rd32(e + 42U);
            if (cur + 46U + name_len > cd.size()) break;

            const std::string_view raw_name(
                reinterpret_cast<const char*>(e + 46U), name_len);
            if (!raw_name.empty() && raw_name.back() != '/' && (method == 0U || method == 8U)) {
                const std::string key = normalize_virtual_path(raw_name);
                if (!key.empty()) {
                    // First mounted archive wins (mods > DLC 010 > ... > data_001).
                    index_.try_emplace(key, IndexedEntry{arch_idx, method, comp_size, uncomp_size, local_off});
                }
            }
            cur += 46U + name_len + extra_len + comment_len;
        }
    }

    static bool extract_entry(const std::filesystem::path& archive_path,
                              const IndexedEntry& loc,
                              std::vector<std::uint8_t>& out,
                              std::size_t want = kMaxAssetBytes,
                              bool from_end = false) {
        std::ifstream in(archive_path, std::ios::binary);
        if (!in.is_open()) return false;
        std::uint8_t lhdr[30]{};
        in.seekg(static_cast<std::streamoff>(loc.local_header_off), std::ios::beg);
        if (!in.read(reinterpret_cast<char*>(lhdr), 30) || rd32(lhdr) != 0x04034B50U) {
            return false;
        }
        const std::uint16_t name_len = rd16(lhdr + 26U);
        const std::uint16_t extra_len = rd16(lhdr + 28U);
        const std::uint64_t data_off =
            static_cast<std::uint64_t>(loc.local_header_off) + 30U + name_len + extra_len;

        // Sizes come from the archive: never allocate more than it can hold or an asset can need.
        in.seekg(0, std::ios::end);
        const std::int64_t end = in.tellg();
        if (end < 0) return false;
        const std::uint64_t file_size = static_cast<std::uint64_t>(end);
        if (data_off + loc.comp_size > file_size || loc.uncomp_size > kMaxAssetBytes) return false;

        // Deflate never needs much more than it gives: enough for the first `want` bytes, if only those count.
        const bool part = want < loc.uncomp_size;
        const std::uint32_t comp_size =
            part ? static_cast<std::uint32_t>(std::min<std::size_t>(loc.comp_size, want + want / 8U + 1024U)) : loc.comp_size;
        std::vector<std::uint8_t> comp(comp_size);
        in.seekg(static_cast<std::streamoff>(data_off), std::ios::beg);
        if (comp_size > 0U && !in.read(reinterpret_cast<char*>(comp.data()), static_cast<std::streamsize>(comp_size))) {
            return false;
        }

        if (loc.method == 0U) {
            if (part && from_end) {
                comp.resize(std::min(comp.size(), want));
                in.seekg(static_cast<std::streamoff>(data_off + loc.comp_size - comp.size()), std::ios::beg);
                if (!in.read(reinterpret_cast<char*>(comp.data()), static_cast<std::streamsize>(comp.size()))) return false;
            }
            out = std::move(comp);
            if (part) out.resize(std::min(out.size(), want));
            return true;
        }
        if (loc.method == 8U) {
#if defined(OBS_HAS_ZLIB)
            if (loc.uncomp_size == 0U) return true;
            out.resize(part ? want : loc.uncomp_size);
            z_stream zs{};
            zs.next_in = comp.data();
            zs.avail_in = static_cast<uInt>(comp.size());
            zs.next_out = out.data();
            zs.avail_out = static_cast<uInt>(out.size());
            if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) {
                out.clear();
                return false;
            }
            const int rc = inflate(&zs, part ? Z_SYNC_FLUSH : Z_FINISH);
            const std::size_t produced = static_cast<std::size_t>(zs.total_out);
            inflateEnd(&zs);
            if (part ? produced != want : (rc != Z_STREAM_END || produced != loc.uncomp_size)) {
                out.clear();
                return false;
            }
            out.resize(produced);
            return true;
#else
            return false;
#endif
        }
        return false;
    }

    mutable std::mutex mu_;
    mutable obs::platform::DirCache loose_names_;
    std::filesystem::path install_dir_;
    std::filesystem::path data_dir_;
    std::vector<std::filesystem::path> archives_;
    std::unordered_map<std::string, IndexedEntry> index_;
};

}  // namespace obs::recomp
