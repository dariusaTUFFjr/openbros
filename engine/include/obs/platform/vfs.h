// Platform seam: virtual file system + non-destructive Battle Brothers mod hide-list.
//
// Adapted from OpenWSE2 `wse/platform/vfs.h` for OpenBros (`obs::platform`):
//   * `/` and `\` both separate components (Windows paths inside Battle Brothers).
//   * Lookups are ASCII case-insensitive.
//   * Paths are relative to the VFS root; `..` cannot escape above root; HostVfs refuses
//     symlinks resolving outside root.
//   * `ModHideList` filters disabled `data/*.zip` mods non-destructively without touching
//     or deleting the user's files on disk or SAF.

#pragma once

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <io.h>
#else
#include <cerrno>
#include <unistd.h>
#endif

namespace obs::platform {

struct VfsEntry {
    std::string name;
    bool is_directory = false;
};

constexpr char ascii_lower(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

inline std::string ascii_lower(std::string_view text) {
    std::string out(text);
    for (char& c : out) c = ascii_lower(c);
    return out;
}

// The order in which Windows lists a folder: by the upper-case names. It decides which mod wins when two of
// them change the same file ('_' comes after the letters, and "Mod_b" after "mod_a").
inline bool windows_name_less(std::string_view a, std::string_view b) noexcept {
    const auto upper = [](char c) noexcept {
        return static_cast<unsigned char>((c >= 'a' && c <= 'z') ? c - 'a' + 'A' : c);
    };
    return std::lexicographical_compare(a.begin(), a.end(), b.begin(), b.end(),
                                        [upper](char x, char y) noexcept { return upper(x) < upper(y); });
}

inline std::optional<std::vector<std::string>> split_path(std::string_view path) {
    std::vector<std::string> parts;
    std::size_t begin = 0U;
    while (begin <= path.size()) {
        std::size_t end = begin;
        while (end < path.size() && path[end] != '/' && path[end] != '\\') ++end;
        const std::string_view part = path.substr(begin, end - begin);
        if (part.find(':') != std::string_view::npos ||
            part.find('\0') != std::string_view::npos) {
            return std::nullopt;
        }
        if (part == "..") {
            if (parts.empty()) return std::nullopt;
            parts.pop_back();
        } else if (!part.empty() && part != ".") {
            parts.emplace_back(part);
        }
        begin = end + 1U;
    }
    return parts;
}

inline std::optional<std::string> normalize_path(std::string_view path) {
    auto parts = split_path(path);
    if (!parts) return std::nullopt;
    std::string key;
    for (const std::string& part : *parts) {
        if (!key.empty()) key.push_back('/');
        key += ascii_lower(part);
    }
    return key;
}

inline std::string normalize_vfs_path(std::string_view raw) {
    auto norm = normalize_path(raw);
    return norm ? *norm : std::string{};
}

// Thread-safe non-destructive hide-list for disabled Battle Brothers `data/*.zip` mods
// (or any disabled `data/` archive). PhysFS discovers mods via Win32 `FindFirstFileA/W` +
// `CreateFileA/W`; hiding disabled filenames in the VFS/Win32 seam prevents them from
// loading without ever moving or deleting user files.
class ModHideList {
public:
    void set_hidden(std::string_view filename_or_rel_path, bool hidden) {
        const std::string key = normalize_key(filename_or_rel_path);
        if (key.empty()) return;
        std::lock_guard<std::mutex> lock(mu_);
        if (hidden) {
            hidden_.insert(key);
        } else {
            hidden_.erase(key);
        }
    }

    void replace_all(const std::vector<std::string>& filenames) {
        std::lock_guard<std::mutex> lock(mu_);
        hidden_.clear();
        for (const auto& f : filenames) {
            const std::string key = normalize_key(f);
            if (!key.empty()) hidden_.insert(key);
        }
    }

    void clear() {
        std::lock_guard<std::mutex> lock(mu_);
        hidden_.clear();
    }

    [[nodiscard]] bool is_hidden_path(std::string_view path) const {
        if (path.empty()) return false;
        std::string norm;
        norm.reserve(path.size());
        for (char c : path) {
            norm.push_back(c == '\\' ? '/' : ascii_lower(c));
        }
        // Extract basename (and optional `data/<basename>`).
        const std::size_t slash = norm.rfind('/');
        const std::string_view base =
            (slash == std::string_view::npos) ? std::string_view(norm) : std::string_view(norm).substr(slash + 1U);
        if (base.empty()) return false;

        std::lock_guard<std::mutex> lock(mu_);
        if (hidden_.empty()) return false;
        if (hidden_.count(std::string(base)) != 0U) return true;
        if (hidden_.count(norm) != 0U) return true;
        // Also check `data/<base>` if the path ends with `/data/<base>`.
        const std::string data_key = std::string("data/") + std::string(base);
        if (hidden_.count(data_key) != 0U) {
            if (norm == data_key ||
                (norm.size() > data_key.size() &&
                 norm[norm.size() - data_key.size() - 1U] == '/' &&
                 norm.compare(norm.size() - data_key.size(), data_key.size(), data_key) == 0)) {
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] std::size_t size() const {
        std::lock_guard<std::mutex> lock(mu_);
        return hidden_.size();
    }

    [[nodiscard]] std::vector<std::string> snapshot() const {
        std::lock_guard<std::mutex> lock(mu_);
        std::vector<std::string> out(hidden_.begin(), hidden_.end());
        std::sort(out.begin(), out.end());
        return out;
    }

private:
    static std::string normalize_key(std::string_view raw) {
        std::string s;
        s.reserve(raw.size());
        for (char c : raw) {
            s.push_back(c == '\\' ? '/' : ascii_lower(c));
        }
        while (!s.empty() && s.front() == '/') s.erase(s.begin());
        while (!s.empty() && s.back() == '/') s.pop_back();
        return s;
    }

    mutable std::mutex mu_;
    std::unordered_set<std::string> hidden_;
};

class Vfs {
public:
    virtual ~Vfs() = default;

    virtual bool read_file(std::string_view path, std::vector<std::uint8_t>& out) = 0;
    virtual bool write_file(std::string_view path, std::span<const std::uint8_t> data) = 0;
    virtual bool remove_file(std::string_view path) = 0;
    virtual bool list_dir(std::string_view path, std::vector<VfsEntry>& out) = 0;
    virtual bool is_file(std::string_view path) = 0;
    virtual bool is_dir(std::string_view path) = 0;

    virtual bool make_dir(std::string_view /*path*/) { return false; }
    virtual bool remove_dir(std::string_view /*path*/) { return false; }
    virtual bool rename_file(std::string_view /*from*/, std::string_view /*to*/) { return false; }
    virtual bool append_file(std::string_view /*path*/, std::span<const std::uint8_t> /*data*/) { return false; }

    virtual bool find_entry(std::string_view path, VfsEntry& out) {
        const std::size_t cut = path.rfind('/');
        const std::string_view parent =
            cut == std::string_view::npos ? std::string_view{} : path.substr(0, cut);
        const std::string_view leaf =
            cut == std::string_view::npos ? path : path.substr(cut + 1U);
        if (leaf.empty()) return false;
        std::vector<VfsEntry> entries;
        if (!list_dir(parent, entries)) return false;
        for (VfsEntry& e : entries) {
            if (e.name.size() != leaf.size()) continue;
            bool same = true;
            for (std::size_t i = 0; i < leaf.size() && same; ++i) {
                same = ascii_lower(e.name[i]) == ascii_lower(leaf[i]);
            }
            if (same) {
                out = std::move(e);
                return true;
            }
        }
        return false;
    }

    virtual bool file_size(std::string_view path, std::uint64_t& size) {
        std::vector<std::uint8_t> bytes;
        if (!read_file(path, bytes)) return false;
        size = bytes.size();
        return true;
    }

    virtual bool file_stamp(std::string_view path,
                            std::uint64_t& size,
                            std::int64_t& mtime_ms) {
        mtime_ms = 0;
        return file_size(path, size);
    }

    virtual bool read_text(std::string_view path, std::string& out) {
        std::vector<std::uint8_t> bytes;
        if (!read_file(path, bytes)) return false;
        out.assign(bytes.begin(), bytes.end());
        return true;
    }

    bool write_text(std::string_view path, std::string_view text) {
        return write_file(path, std::span<const std::uint8_t>(
            reinterpret_cast<const std::uint8_t*>(text.data()), text.size()));
    }

    // M0 convenience overloads (preserved for `OverlayVfs` and existing callers).
    [[nodiscard]] bool exists(std::string_view path) {
        return is_file(path) || is_dir(path);
    }

    [[nodiscard]] std::optional<std::vector<std::uint8_t>> read_all(std::string_view path) {
        std::vector<std::uint8_t> out;
        if (!read_file(path, out)) return std::nullopt;
        return out;
    }

    bool write_all(std::string_view path, const std::vector<std::uint8_t>& bytes) {
        return write_file(path, bytes);
    }

    [[nodiscard]] std::vector<std::string> list_dir(std::string_view path) {
        std::vector<VfsEntry> entries;
        std::vector<std::string> names;
        if (!list_dir(path, entries)) return names;
        names.reserve(entries.size());
        for (auto& e : entries) names.push_back(std::move(e.name));
        return names;
    }
};

class MemoryVfs final : public Vfs {
public:
    using Vfs::list_dir;
    bool file_size(std::string_view path, std::uint64_t& size) override {
        const auto key = normalize_path(path);
        if (!key) return false;
        const auto it = files_.find(*key);
        if (it == files_.end()) return false;
        size = it->second.data.size();
        return true;
    }

    bool file_stamp(std::string_view path,
                    std::uint64_t& size,
                    std::int64_t& mtime_ms) override {
        const auto key = normalize_path(path);
        if (!key) return false;
        const auto it = files_.find(*key);
        if (it == files_.end()) return false;
        size = it->second.data.size();
        mtime_ms = it->second.mtime_ms;
        return true;
    }

    bool read_file(std::string_view path, std::vector<std::uint8_t>& out) override {
        const auto key = normalize_path(path);
        if (!key) return false;
        const auto it = files_.find(*key);
        if (it == files_.end()) return false;
        out = it->second.data;
        ++reads_;
        return true;
    }

    bool read_text(std::string_view path, std::string& out) override {
        const auto key = normalize_path(path);
        if (!key) return false;
        const auto it = files_.find(*key);
        if (it == files_.end()) return false;
        out.assign(it->second.data.begin(), it->second.data.end());
        ++reads_;
        return true;
    }

    bool write_file(std::string_view path, std::span<const std::uint8_t> data) override {
        const auto parts = split_path(path);
        if (!parts || parts->empty()) return false;
        std::string key;
        for (std::size_t i = 0; i < parts->size(); ++i) {
            if (i != 0U) key.push_back('/');
            key += ascii_lower((*parts)[i]);
            if (i + 1U == parts->size()) break;
            if (files_.count(key) != 0U) return false;
            dirs_.emplace(key, (*parts)[i]);
        }
        if (dirs_.count(key) != 0U) return false;
        File& file = files_[key];
        if (file.name.empty()) file.name = parts->back();
        file.data.assign(data.begin(), data.end());
        file.mtime_ms = ++clock_ms_;
        return true;
    }

    bool remove_file(std::string_view path) override {
        const auto key = normalize_path(path);
        return key && files_.erase(*key) != 0U;
    }

    bool rename_file(std::string_view from, std::string_view to) override {
        const auto from_key = normalize_path(from);
        const auto parts = split_path(to);
        if (!from_key || !parts || parts->empty()) return false;
        const auto src = files_.find(*from_key);
        if (src == files_.end()) return false;
        std::string to_key;
        for (std::size_t i = 0; i < parts->size(); ++i) {
            if (i != 0U) to_key.push_back('/');
            to_key += ascii_lower((*parts)[i]);
        }
        if (dirs_.count(to_key) != 0U) return false;
        if (to_key == *from_key) return true;
        File moved = std::move(src->second);
        files_.erase(src);
        moved.name = parts->back();
        files_.insert_or_assign(std::move(to_key), std::move(moved));
        return true;
    }

    bool list_dir(std::string_view path, std::vector<VfsEntry>& out) override {
        const auto key = normalize_path(path);
        if (!key || (!key->empty() && dirs_.count(*key) == 0U)) return false;
        out.clear();
        const std::string prefix = key->empty() ? std::string() : *key + "/";
        std::map<std::string, VfsEntry> sorted;
        const auto direct_child = [&](const std::string& candidate) {
            return candidate.size() > prefix.size() &&
                   candidate.compare(0, prefix.size(), prefix) == 0 &&
                   candidate.find('/', prefix.size()) == std::string::npos;
        };
        for (const auto& [name, original] : dirs_) {
            if (direct_child(name)) sorted[name.substr(prefix.size())] = {original, true};
        }
        for (const auto& [name, file] : files_) {
            if (direct_child(name)) sorted[name.substr(prefix.size())] = {file.name, false};
        }
        for (auto& [_, entry] : sorted) out.push_back(std::move(entry));
        return true;
    }

    bool is_file(std::string_view path) override {
        const auto key = normalize_path(path);
        return key && files_.count(*key) != 0U;
    }

    bool is_dir(std::string_view path) override {
        const auto key = normalize_path(path);
        return key && (key->empty() || dirs_.count(*key) != 0U);
    }

    bool make_dir(std::string_view path) override {
        const auto parts = split_path(path);
        if (!parts || parts->empty()) return false;
        std::string key;
        for (std::size_t i = 0; i < parts->size(); ++i) {
            if (i != 0U) key.push_back('/');
            key += ascii_lower((*parts)[i]);
            if (files_.count(key) != 0U) return false;
            if (i + 1U == parts->size()) {
                if (dirs_.count(key) != 0U) return false;
                dirs_.emplace(key, (*parts)[i]);
                return true;
            }
            if (dirs_.count(key) == 0U) return false;
        }
        return false;
    }

    [[nodiscard]] std::uint64_t read_count() const noexcept { return reads_; }

private:
    struct File {
        std::string name;
        std::vector<std::uint8_t> data;
        std::int64_t mtime_ms = 0;
    };
    std::map<std::string, File> files_;
    std::map<std::string, std::string> dirs_;
    std::int64_t clock_ms_ = 1000;
    std::uint64_t reads_ = 0U;
};

class HostVfs final : public Vfs {
public:
    using Vfs::list_dir;
    explicit HostVfs(std::filesystem::path root) : root_(std::move(root)) {
        std::error_code ec;
        auto absolute = std::filesystem::absolute(root_, ec);
        if (!ec) root_ = std::move(absolute);
        auto canonical = std::filesystem::weakly_canonical(root_, ec);
        if (!ec) canonical_root_ = std::move(canonical);
    }

    bool read_file(std::string_view path, std::vector<std::uint8_t>& out) override {
        return read_into(path, out);
    }

    bool read_text(std::string_view path, std::string& out) override {
        return read_into(path, out);
    }

    bool write_file(std::string_view path, std::span<const std::uint8_t> data) override {
        std::error_code ec;
        std::filesystem::create_directories(root_, ec);
        auto real = resolve(path, true);
        if (!real) return false;
        if (std::filesystem::is_directory(*real, ec) && !ec) return false;
        std::filesystem::create_directories(real->parent_path(), ec);
        std::filesystem::path tmp = *real;
        tmp += ".obs-tmp";
        if (escapes_root(tmp)) return false;
        std::FILE* file = std::fopen(tmp.string().c_str(), "wb");
        if (file == nullptr) return false;
        bool ok = data.empty() ||
                  std::fwrite(data.data(), 1U, data.size(), file) == data.size();
        if (ok && std::fflush(file) != 0) ok = false;
#ifdef _WIN32
        if (ok && ::_commit(::_fileno(file)) != 0) ok = false;
#else
        if (ok && ::fsync(::fileno(file)) != 0 && errno != EINVAL) ok = false;
#endif
        if (std::fclose(file) != 0) ok = false;
        if (!ok) {
            std::filesystem::remove(tmp, ec);
            return false;
        }
        std::filesystem::rename(tmp, *real, ec);
        if (ec) {
            std::filesystem::remove(tmp, ec);
            return false;
        }
        return true;
    }

    bool remove_file(std::string_view path) override {
        const auto real = resolve(path, false);
        if (!real) return false;
        std::error_code ec;
        if (!std::filesystem::is_regular_file(*real, ec) || ec) return false;
        return std::filesystem::remove(*real, ec) && !ec;
    }

    bool rename_file(std::string_view from, std::string_view to) override {
        const auto src = resolve(from, false);
        const auto dst = resolve(to, true);
        if (!src || !dst) return false;
        std::error_code ec;
        if (!std::filesystem::is_regular_file(*src, ec) || ec) return false;
        std::filesystem::rename(*src, *dst, ec);
        return !ec;
    }

    bool list_dir(std::string_view path, std::vector<VfsEntry>& out) override {
        const auto real = resolve(path, false);
        if (!real) return false;
        std::error_code ec;
        std::filesystem::directory_iterator it(*real, ec);
        if (ec) return false;
        std::multimap<std::string, VfsEntry> sorted;
        for (const std::filesystem::directory_iterator end; it != end; it.increment(ec)) {
            if (ec) return false;
            std::error_code type_ec;
            VfsEntry entry{it->path().filename().string(), it->is_directory(type_ec)};
            sorted.emplace(ascii_lower(entry.name), std::move(entry));
        }
        out.clear();
        for (auto& [_, entry] : sorted) out.push_back(std::move(entry));
        return true;
    }

    bool is_file(std::string_view path) override {
        const auto real = resolve(path, false);
        std::error_code ec;
        return real && std::filesystem::is_regular_file(*real, ec) && !ec;
    }

    bool is_dir(std::string_view path) override {
        const auto real = resolve(path, false);
        std::error_code ec;
        return real && std::filesystem::is_directory(*real, ec) && !ec;
    }

    bool make_dir(std::string_view path) override {
        std::error_code ec;
        std::filesystem::create_directories(root_, ec);
        const auto real = resolve(path, true);
        if (!real) return false;
        return std::filesystem::create_directory(*real, ec) && !ec;
    }

    bool file_size(std::string_view path, std::uint64_t& size) override {
        const auto real = resolve(path, false);
        if (!real) return false;
        std::error_code ec;
        if (!std::filesystem::is_regular_file(*real, ec) || ec) return false;
        const auto n = std::filesystem::file_size(*real, ec);
        if (ec) return false;
        size = n;
        return true;
    }

    bool file_stamp(std::string_view path,
                    std::uint64_t& size,
                    std::int64_t& mtime_ms) override {
        const auto real = resolve(path, false);
        if (!real) return false;
        std::error_code ec;
        if (!std::filesystem::is_regular_file(*real, ec) || ec) return false;
        const auto n = std::filesystem::file_size(*real, ec);
        if (ec) return false;
        const auto ftime = std::filesystem::last_write_time(*real, ec);
        if (ec) return false;
        size = n;
        mtime_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                       ftime.time_since_epoch())
                       .count();
        return true;
    }

private:
    template <typename Out>
    bool read_into(std::string_view path, Out& out) const {
        const auto real = resolve(path, false);
        if (!real) return false;
        std::error_code ec;
        if (!std::filesystem::is_regular_file(*real, ec) || ec) return false;
        std::FILE* file = std::fopen(real->string().c_str(), "rb");
        if (file == nullptr) return false;
        out.clear();
        std::uint8_t chunk[16384];
        std::size_t got = 0U;
        while ((got = std::fread(chunk, 1U, sizeof chunk, file)) != 0U) {
            out.insert(out.end(), chunk, chunk + got);
        }
        const bool ok = std::ferror(file) == 0;
        std::fclose(file);
        if (!ok) out.clear();
        return ok;
    }

    std::optional<std::filesystem::path> resolve(std::string_view path, bool for_create) const {
        const auto parts = split_path(path);
        if (!parts) return std::nullopt;
        std::filesystem::path cur = root_;
        for (std::size_t i = 0; i < parts->size(); ++i) {
            const std::string& part = (*parts)[i];
            const bool last = (i + 1U == parts->size());
            std::error_code ec;
            std::filesystem::path exact = cur / part;
            if (std::filesystem::exists(exact, ec) && !ec) {
                cur = std::move(exact);
            } else {
                const std::string want = ascii_lower(part);
                bool found = false;
                if (std::filesystem::is_directory(cur, ec) && !ec) {
                    for (const auto& entry : std::filesystem::directory_iterator(cur, ec)) {
                        if (ascii_lower(entry.path().filename().string()) == want) {
                            cur = entry.path();
                            found = true;
                            break;
                        }
                    }
                }
                if (!found) {
                    if (for_create && last) {
                        return !escapes_root(exact) ? std::optional(exact) : std::nullopt;
                    }
                    return std::nullopt;
                }
            }
            if (!last && !inside_root(cur)) return std::nullopt;
        }
        if (escapes_root(cur)) return std::nullopt;
        return cur;
    }

    bool escapes_root(const std::filesystem::path& target) const {
        if (canonical_root_.empty()) return true;
        std::error_code ec;
        const auto st = std::filesystem::symlink_status(target, ec);
        if (ec || st.type() != std::filesystem::file_type::symlink) return false;
        return !inside_root(target);
    }

    bool inside_root(const std::filesystem::path& target) const {
        if (canonical_root_.empty()) return false;
        std::error_code ec;
        const auto real = std::filesystem::weakly_canonical(target, ec);
        if (ec) return false;
        auto r = canonical_root_.begin();
        auto t = real.begin();
        for (; r != canonical_root_.end(); ++r, ++t) {
            if (t == real.end() || *r != *t) return false;
        }
        return true;
    }

    std::filesystem::path root_;
    std::filesystem::path canonical_root_;
};

// Copy-on-write overlay: reads check `user` first (unless tombstoned), then `install`; writes go to `user`.
class OverlayVfs final : public Vfs {
public:
    using Vfs::list_dir;
    OverlayVfs(Vfs& install, Vfs& user) : install_(install), user_(user) {}

    bool read_file(std::string_view path, std::vector<std::uint8_t>& out) override {
        const std::string key = normalize_vfs_path(path);
        if (user_.read_file(key, out)) return true;
        if (deleted_.count(key) != 0U) return false;
        return install_.read_file(key, out);
    }

    bool write_file(std::string_view path, std::span<const std::uint8_t> data) override {
        const std::string key = normalize_vfs_path(path);
        deleted_.erase(key);
        return user_.write_file(key, data);
    }

    bool remove_file(std::string_view path) override {
        const std::string key = normalize_vfs_path(path);
        const bool had_user = user_.remove_file(key);
        const bool had_install = install_.is_file(key);
        if (had_install) deleted_[key] = true;
        return had_user || had_install;
    }

    bool list_dir(std::string_view path, std::vector<VfsEntry>& out) override {
        const std::string prefix = normalize_vfs_path(path);
        std::map<std::string, VfsEntry> merged;
        std::vector<VfsEntry> tmp;
        if (install_.list_dir(prefix, tmp)) {
            for (auto& e : tmp) {
                const std::string full = prefix.empty() ? ascii_lower(e.name) : prefix + "/" + ascii_lower(e.name);
                if (deleted_.count(full) == 0U) {
                    merged[ascii_lower(e.name)] = std::move(e);
                }
            }
        }
        tmp.clear();
        if (user_.list_dir(prefix, tmp)) {
            for (auto& e : tmp) {
                merged[ascii_lower(e.name)] = std::move(e);
            }
        }
        out.clear();
        for (auto& [_, e] : merged) out.push_back(std::move(e));
        return !out.empty() || is_dir(prefix);
    }

    bool is_file(std::string_view path) override {
        const std::string key = normalize_vfs_path(path);
        if (user_.is_file(key)) return true;
        if (deleted_.count(key) != 0U) return false;
        return install_.is_file(key);
    }

    bool is_dir(std::string_view path) override {
        const std::string key = normalize_vfs_path(path);
        return user_.is_dir(key) || install_.is_dir(key);
    }

private:
    Vfs& install_;
    Vfs& user_;
    std::map<std::string, bool> deleted_;
};

}  // namespace obs::platform
