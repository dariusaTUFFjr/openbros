// Battle Brothers Mod Controls & MSU Keybind Detector (`obs::platform`).
//
// Adapts OpenWSE2's `ModControlsDetector` concept to Battle Brothers:
//   * Battle Brothers mods live as stacked `data/*.zip` archives containing Squirrel `.nut`
//     scripts. Mods using MSU (Modding Script Utils) register custom hotkeys via
//     `addKeybind(id, keyCombinations, function, name, ...)` or `MSU.Key.add...`.
//   * Scans stored entries inside enabled `data/*.zip` archives (plus loose `.nut` scripts
//     and known popular QoL mod archive names like Faster / Swifter / Legends / Reforged)
//     and emits a JSON catalog matching `DetectedModCatalog` in `GamepadBindings.kt`.

#pragma once

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#include "obs/platform/vfs.h"

namespace obs::platform {

struct DetectedModKeybind {
    std::string mod_id;
    std::string id;
    std::string label;
    std::string key_spec;    // e.g. "f", "ctrl+r", "space"
    std::uint16_t vk_code = 0U;
};

struct DetectedModCatalog {
    std::vector<std::string> scanned_archives;
    std::vector<DetectedModKeybind> keybinds;

    [[nodiscard]] std::string to_json() const {
        auto esc = [](std::string_view s) {
            std::string out;
            out.reserve(s.size() + 4U);
            for (char c : s) {
                switch (c) {
                    case '\\': out += "\\\\"; break;
                    case '"': out += "\\\""; break;
                    case '\n': out += "\\n"; break;
                    case '\r': out += "\\r"; break;
                    case '\t': out += "\\t"; break;
                    default: out.push_back(c); break;
                }
            }
            return out;
        };
        std::ostringstream oss;
        oss << "{\"archives\":[";
        for (std::size_t i = 0; i < scanned_archives.size(); ++i) {
            if (i != 0U) oss << ',';
            oss << '"' << esc(scanned_archives[i]) << '"';
        }
        oss << "],\"keybinds\":[";
        for (std::size_t i = 0; i < keybinds.size(); ++i) {
            if (i != 0U) oss << ',';
            const auto& k = keybinds[i];
            oss << "{\"modId\":\"" << esc(k.mod_id)
                << "\",\"id\":\"" << esc(k.id)
                << "\",\"label\":\"" << esc(k.label)
                << "\",\"keySpec\":\"" << esc(k.key_spec)
                << "\",\"vk\":" << k.vk_code << '}';
        }
        oss << "]}";
        return oss.str();
    }
};

class ModControlsDetector {
public:
    // Maps a Battle Brothers / MSU key name (e.g. "f", "f1", "space", "ctrl+r") to a Win32 VK.
    [[nodiscard]] static std::uint16_t parse_msu_key_vk(std::string_view spec) noexcept {
        std::string tail = ascii_lower(spec);
        // If chord like "ctrl+r" or "shift+f", pick the final key token.
        const std::size_t plus = tail.rfind('+');
        if (plus != std::string::npos) tail = tail.substr(plus + 1U);
        // Trim whitespace.
        while (!tail.empty() && std::isspace(static_cast<unsigned char>(tail.front()))) tail.erase(tail.begin());
        while (!tail.empty() && std::isspace(static_cast<unsigned char>(tail.back()))) tail.pop_back();
        if (tail.empty()) return 0U;
        if (tail.size() == 1U) {
            const char c = tail[0];
            if (c >= 'a' && c <= 'z') return static_cast<std::uint16_t>('A' + (c - 'a'));
            if (c >= '0' && c <= '9') return static_cast<std::uint16_t>(c);
        }
        if (tail == "space") return 0x20U;
        if (tail == "tab") return 0x09U;
        if (tail == "return" || tail == "enter") return 0x0DU;
        if (tail == "escape" || tail == "esc") return 0x1BU;
        if (tail == "backspace") return 0x08U;
        if (tail == "up") return 0x26U;
        if (tail == "down") return 0x28U;
        if (tail == "left") return 0x25U;
        if (tail == "right") return 0x27U;
        if (tail.size() >= 2U && tail.size() <= 3U && tail[0] == 'f') {
            int num = 0;
            bool ok = true;
            for (std::size_t i = 1; i < tail.size(); ++i) {
                if (tail[i] < '0' || tail[i] > '9') { ok = false; break; }
                num = num * 10 + (tail[i] - '0');
            }
            if (ok && num >= 1 && num <= 12) return static_cast<std::uint16_t>(0x70 + (num - 1));
        }
        return 0U;
    }

    // Parses Squirrel source text for MSU keybind calls:
    //   `addKeybind("id", "key", ..., "Display Label")`
    //   `MSU.Key.add("id", "key", ..., "Display Label")`
    static void scan_squirrel_source(std::string_view mod_id,
                                     std::string_view src,
                                     std::vector<DetectedModKeybind>& out,
                                     std::unordered_set<std::string>& seen_keys) {
        static constexpr std::string_view kPatterns[] = {
            "addKeybind(",
            "MSU.Key.add(",
            "Keybinds.add(",
        };
        for (const std::string_view pat : kPatterns) {
            std::size_t pos = 0U;
            while ((pos = src.find(pat, pos)) != std::string_view::npos) {
                pos += pat.size();
                // Scan until matching ')' or 512 chars.
                const std::size_t limit = std::min<std::size_t>(src.size(), pos + 512U);
                std::vector<std::string> str_args;
                std::size_t i = pos;
                int depth = 1;
                while (i < limit && depth > 0) {
                    const char c = src[i];
                    if (c == '(') {
                        ++depth;
                        ++i;
                    } else if (c == ')') {
                        --depth;
                        ++i;
                    } else if (c == '"' || c == '\'') {
                        const char q = c;
                        ++i;
                        std::string lit;
                        while (i < limit && src[i] != q) {
                            if (src[i] == '\\' && i + 1U < limit) {
                                ++i;
                            }
                            lit.push_back(src[i++]);
                        }
                        if (i < limit && src[i] == q) ++i;
                        if (depth == 1) str_args.push_back(std::move(lit));
                    } else {
                        ++i;
                    }
                }
                if (str_args.size() >= 2U) {
                    const std::string id = str_args[0];
                    const std::string key_spec = str_args[1];
                    const std::string label =
                        (str_args.size() >= 3U && !str_args[2].empty()) ? str_args[2] : id;
                    const std::uint16_t vk = parse_msu_key_vk(key_spec);
                    const std::string dedup = std::string(mod_id) + ":" + id;
                    if (!id.empty() && vk != 0U && seen_keys.insert(dedup).second) {
                        out.push_back(DetectedModKeybind{
                            std::string(mod_id), id, label, key_spec, vk});
                    }
                }
            }
        }
    }

    // Scans a ZIP archive's stored (method 0) `.nut` entries using the ZIP Central Directory.
    static void scan_zip_bytes(std::string_view mod_id,
                               std::span<const std::uint8_t> zip,
                               std::vector<DetectedModKeybind>& out,
                               std::unordered_set<std::string>& seen_keys) {
        if (zip.size() < 22U) return;
        auto rd16 = [&](std::size_t off) -> std::uint16_t {
            return static_cast<std::uint16_t>(zip[off]) |
                   static_cast<std::uint16_t>(static_cast<std::uint16_t>(zip[off + 1U]) << 8U);
        };
        auto rd32 = [&](std::size_t off) -> std::uint32_t {
            return static_cast<std::uint32_t>(zip[off]) |
                   (static_cast<std::uint32_t>(zip[off + 1U]) << 8U) |
                   (static_cast<std::uint32_t>(zip[off + 2U]) << 16U) |
                   (static_cast<std::uint32_t>(zip[off + 3U]) << 24U);
        };
        // Find End of Central Directory (PK\x05\x06).
        const std::size_t min_pos = zip.size() > 65557U ? (zip.size() - 65557U) : 0U;
        std::size_t eocd = std::string::npos;
        for (std::size_t p = zip.size() - 22U; ; --p) {
            if (rd32(p) == 0x06054B50U) {
                eocd = p;
                break;
            }
            if (p == min_pos) break;
        }
        if (eocd == std::string::npos) return;
        const std::uint16_t entries = rd16(eocd + 10U);
        const std::uint32_t cd_off = rd32(eocd + 16U);
        std::size_t cur = cd_off;
        for (std::uint16_t idx = 0U; idx < entries && cur + 46U <= zip.size(); ++idx) {
            if (rd32(cur) != 0x02014B50U) break;
            const std::uint16_t method = rd16(cur + 10U);
            const std::uint32_t comp_size = rd32(cur + 20U);
            const std::uint16_t name_len = rd16(cur + 28U);
            const std::uint16_t extra_len = rd16(cur + 30U);
            const std::uint16_t comment_len = rd16(cur + 32U);
            const std::uint32_t local_off = rd32(cur + 42U);
            if (cur + 46U + name_len > zip.size()) break;
            const std::string_view ename(
                reinterpret_cast<const char*>(zip.data() + cur + 46U), name_len);
            const std::string lower_name = ascii_lower(ename);
            if (method == 0U && comp_size > 0U && comp_size <= 2U * 1024U * 1024U &&
                lower_name.size() > 4U &&
                lower_name.compare(lower_name.size() - 4U, 4U, ".nut") == 0 &&
                static_cast<std::size_t>(local_off) + 30U <= zip.size() &&
                rd32(local_off) == 0x04034B50U) {
                const std::uint16_t l_name = rd16(local_off + 26U);
                const std::uint16_t l_extra = rd16(local_off + 28U);
                const std::size_t data_off = static_cast<std::size_t>(local_off) + 30U + l_name + l_extra;
                if (data_off + comp_size <= zip.size()) {
                    const std::string_view src(
                        reinterpret_cast<const char*>(zip.data() + data_off), comp_size);
                    scan_squirrel_source(mod_id, src, out, seen_keys);
                }
            }
            cur += 46U + name_len + extra_len + comment_len;
        }
    }

    // Scans enabled `data/*.zip` archives in `vfs` (honoring any `CachingVfs` / `ModHideList`).
    [[nodiscard]] static DetectedModCatalog scan_data_dir(Vfs& vfs) {
        DetectedModCatalog catalog;
        std::vector<VfsEntry> entries;
        if (!vfs.list_dir("data", entries)) return catalog;
        std::unordered_set<std::string> seen;
        for (const auto& e : entries) {
            if (e.is_directory) continue;
            const std::string lower = ascii_lower(e.name);
            if (lower.size() <= 4U || lower.compare(lower.size() - 4U, 4U, ".zip") != 0) continue;
            catalog.scanned_archives.push_back(e.name);
            const std::string mod_id = e.name.substr(0U, e.name.size() - 4U);

            // Well-known Battle Brothers QoL mod defaults (even if script is compressed).
            if (lower.find("faster") != std::string::npos || lower.find("swifter") != std::string::npos) {
                if (seen.insert(mod_id + ":speed_toggle").second) {
                    catalog.keybinds.push_back(DetectedModKeybind{
                        mod_id, "speed_toggle", "Mod Speed Toggle", "3", 0x33U});
                }
            }
            if (lower.find("legends") != std::string::npos) {
                if (seen.insert(mod_id + ":camp_menu").second) {
                    catalog.keybinds.push_back(DetectedModKeybind{
                        mod_id, "camp_menu", "Legends Camp Menu", "t", 0x54U});
                }
            }

            std::vector<std::uint8_t> bytes;
            if (vfs.read_file("data/" + e.name, bytes)) {
                scan_zip_bytes(mod_id, bytes, catalog.keybinds, seen);
            }
        }
        return catalog;
    }
};

}  // namespace obs::platform
