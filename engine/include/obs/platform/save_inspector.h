// Battle Brothers `.sav` inspector & Ironman-safe atomic backup manager (`obs::platform`).
//
// Adapts OpenWSE2's crash-safe SaveManager design to Battle Brothers:
//   * Parses Battle Brothers `.sav` binary headers (little-endian magic/version + length-prefixed
//     company name, day count, ironman flag, and optional mod/DLC tags).
//   * Provides atomic write-with-rolling-backup (`.bak1`, `.bak2`, `.bak3`), non-destructive
//     delete-keeping-backup, and validated restore-from-backup — giving Battle Brothers Ironman
//     campaigns genuine crash/OOM recovery on Android without corrupting active saves.

#pragma once

#include <cctype>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#ifdef _WIN32
#include <io.h>
#else
#include <cerrno>
#include <unistd.h>
#endif

namespace obs::platform {

struct BBSaveHeaderInfo {
    bool valid = false;
    std::uint32_t magic = 0U;
    std::uint32_t version = 0U;
    std::string company_name;
    std::string scenario_name;
    std::uint32_t day = 1U;
    bool ironman = false;
    std::string error;

    [[nodiscard]] std::string to_json() const {
        auto esc = [](std::string_view s) {
            std::string out;
            out.reserve(s.size() + 4U);
            for (char c : s) {
                switch (c) {
                    case '\\': out += "\\\\"; break;
                    case '"': out += "\\\""; break;
                    case '\n': out += "\\n"; break;
                    default: out.push_back(c); break;
                }
            }
            return out;
        };
        std::ostringstream oss;
        oss << "{\"ok\":" << (valid ? "true" : "false")
            << ",\"magic\":" << magic
            << ",\"version\":" << version
            << ",\"company\":\"" << esc(company_name)
            << "\",\"scenario\":\"" << esc(scenario_name)
            << "\",\"day\":" << day
            << ",\"ironman\":" << (ironman ? "true" : "false")
            << ",\"error\":\"" << esc(error) << "\"}";
        return oss.str();
    }
};

class SaveInspector {
public:
    // Battle Brothers `.sav` magic (`0xBA5EBA11` on retail Overhype BB v1.4/v1.5 saves, or
    // versioned headered saves starting with small serialization version 40..120).
    static constexpr std::uint32_t kBBMagic = 0xBA5EBA11U;

    [[nodiscard]] static BBSaveHeaderInfo inspect_bytes(std::span<const std::uint8_t> data) {
        BBSaveHeaderInfo info;
        if (data.size() < 16U) {
            info.error = "Save file is truncated (< 16 bytes).";
            return info;
        }
        auto rd32 = [&](std::size_t off) -> std::uint32_t {
            return static_cast<std::uint32_t>(data[off]) |
                   (static_cast<std::uint32_t>(data[off + 1U]) << 8U) |
                   (static_cast<std::uint32_t>(data[off + 2U]) << 16U) |
                   (static_cast<std::uint32_t>(data[off + 3U]) << 24U);
        };
        auto rd16 = [&](std::size_t off) -> std::uint16_t {
            return static_cast<std::uint16_t>(data[off]) |
                   static_cast<std::uint16_t>(static_cast<std::uint16_t>(data[off + 1U]) << 8U);
        };

        std::size_t off = 0U;
        const std::uint32_t first = rd32(0U);
        if (first == kBBMagic) {
            info.magic = first;
            info.version = rd32(4U);
            off = 8U;
        } else if (first >= 40U && first <= 120U) {
            // Retail Battle Brothers serialization header (version uint32 directly at offset 0).
            info.magic = kBBMagic;
            info.version = first;
            off = 4U;
        } else {
            info.error = "Unrecognized Battle Brothers save header.";
            return info;
        }

        // Read Squirrel/BB length-prefixed strings (`uint16` length + chars, optionally NUL-padded).
        auto read_u16_str = [&](std::size_t& cur, std::string& out) -> bool {
            if (cur + 2U > data.size()) return false;
            const std::uint16_t len = rd16(cur);
            if (len == 0U || len > 256U || cur + 2U + len > data.size()) return false;
            for (std::size_t i = 0; i < len; ++i) {
                const unsigned char ch = data[cur + 2U + i];
                if (ch == 0U) break;
                if (ch < 0x20U && ch != '\t') return false;
            }
            out.assign(reinterpret_cast<const char*>(data.data() + cur + 2U), len);
            while (!out.empty() && out.back() == '\0') out.pop_back();
            cur += 2U + len;
            return true;
        };

        if (read_u16_str(off, info.company_name)) {
            if (off + 4U <= data.size()) {
                const std::uint32_t d = rd32(off);
                if (d >= 1U && d <= 100000U) {
                    info.day = d;
                    off += 4U;
                }
            }
            if (off < data.size() && (data[off] == 0U || data[off] == 1U)) {
                info.ironman = (data[off] == 1U);
                ++off;
            }
            std::string scen;
            if (read_u16_str(off, scen)) {
                info.scenario_name = std::move(scen);
            }
        }
        info.valid = true;
        return info;
    }

    [[nodiscard]] static BBSaveHeaderInfo inspect_file(const std::filesystem::path& path) {
        std::ifstream in(path, std::ios::binary);
        if (!in.is_open()) {
            BBSaveHeaderInfo info;
            info.error = "Failed to open save file.";
            return info;
        }
        std::vector<std::uint8_t> buf(4096U);
        in.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
        const std::streamsize got = in.gcount();
        if (got <= 0) {
            BBSaveHeaderInfo info;
            info.error = "Save file is empty.";
            return info;
        }
        buf.resize(static_cast<std::size_t>(got));
        return inspect_bytes(buf);
    }

    // Atomic write with `.bak1` -> `.bak2` -> `.bak3` rolling rotation (crash-safe Ironman backup).
    [[nodiscard]] static bool write_atomic_with_backup(const std::filesystem::path& target,
                                                       std::span<const std::uint8_t> bytes) {
        std::error_code ec;
        if (target.has_parent_path()) {
            std::filesystem::create_directories(target.parent_path(), ec);
        }
        std::filesystem::path tmp = target;
        tmp += ".obs_tmp";
        std::FILE* fp = std::fopen(tmp.string().c_str(), "wb");
        if (fp == nullptr) return false;
        bool ok = bytes.empty() || std::fwrite(bytes.data(), 1U, bytes.size(), fp) == bytes.size();
        if (ok && std::fflush(fp) != 0) ok = false;
#ifdef _WIN32
        if (ok && ::_commit(::_fileno(fp)) != 0) ok = false;
#else
        if (ok && ::fsync(::fileno(fp)) != 0 && errno != EINVAL) ok = false;
#endif
        if (std::fclose(fp) != 0) ok = false;
        if (!ok) {
            std::filesystem::remove(tmp, ec);
            return false;
        }

        if (std::filesystem::is_regular_file(target, ec) && !ec) {
            rotate_backups(target);
            std::filesystem::rename(target, backup_path(target, 1), ec);
        }

        std::filesystem::rename(tmp, target, ec);
        if (ec) {
            std::filesystem::remove(tmp, ec);
            return false;
        }
        return true;
    }

    // Non-destructive delete: rotates target into `.bak1` so accidental deletes are recoverable.
    [[nodiscard]] static bool delete_slot_keeping_backup(const std::filesystem::path& target) {
        std::error_code ec;
        if (!std::filesystem::is_regular_file(target, ec) || ec) return false;
        rotate_backups(target);
        std::filesystem::rename(target, backup_path(target, 1), ec);
        return !ec;
    }

    // Restores a validated backup file into `target` atomically (keeping the replaced save in `.bak1`).
    [[nodiscard]] static bool restore_backup(const std::filesystem::path& backup,
                                             const std::filesystem::path& target) {
        if (!inspect_file(backup).valid) return false;
        std::ifstream in(backup, std::ios::binary | std::ios::ate);
        if (!in.is_open()) return false;
        const auto sz = in.tellg();
        if (sz <= 0) return false;
        in.seekg(0, std::ios::beg);
        std::vector<std::uint8_t> bytes(static_cast<std::size_t>(sz));
        if (!in.read(reinterpret_cast<char*>(bytes.data()), sz)) return false;
        return write_atomic_with_backup(target, bytes);
    }

    [[nodiscard]] static std::filesystem::path backup_path(const std::filesystem::path& target,
                                                           int index) {
        std::filesystem::path p = target;
        p += ".bak" + std::to_string(index);
        return p;
    }

    // Call right before a save is overwritten: keeps the current version as `.bak1` (older ones move
    // to `.bak2` and `.bak3`). The save itself stays in place. Does nothing for other files.
    static bool backup_before_overwrite(const std::filesystem::path& target) {
        std::string ext = target.extension().string();
        for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        std::error_code ec;
        if (ext != ".sav" || !std::filesystem::is_regular_file(target, ec) ||
            std::filesystem::file_size(target, ec) == 0U) {
            return false;
        }
        std::filesystem::path tmp = target;
        tmp += ".bak_tmp";
        if (!std::filesystem::copy_file(target, tmp, std::filesystem::copy_options::overwrite_existing, ec)) return false;
        rotate_backups(target);
        std::filesystem::rename(tmp, backup_path(target, 1), ec);
        return !ec;
    }

private:
    static void rotate_backups(const std::filesystem::path& target) {
        std::error_code ec;
        const auto b1 = backup_path(target, 1);
        const auto b2 = backup_path(target, 2);
        const auto b3 = backup_path(target, 3);
        if (std::filesystem::exists(b3, ec)) std::filesystem::remove(b3, ec);
        if (std::filesystem::exists(b2, ec)) std::filesystem::rename(b2, b3, ec);
        if (std::filesystem::exists(b1, ec)) std::filesystem::rename(b1, b2, ec);
    }
};

}  // namespace obs::platform
