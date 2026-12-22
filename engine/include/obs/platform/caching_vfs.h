// Platform seam: thread-safe read-through disk cache over a slow `Vfs` (Android SAF),
// with optional non-destructive `ModHideList` filtering for disabled `data/*.zip` mods.
//
// Ported from OpenWSE2 `wse/platform/caching_vfs.h` for OpenBros (`obs::platform`).

#pragma once

#include <atomic>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>

#include "obs/platform/vfs.h"

namespace obs::platform {

class CachingVfs final : public Vfs {
public:
    using Vfs::list_dir;
    CachingVfs(Vfs& inner,
               std::filesystem::path cache_root,
               const ModHideList* hide_list = nullptr)
        : inner_(inner), cache_root_(std::move(cache_root)), hide_list_(hide_list) {
        load_manifest();
    }

    void set_hide_list(const ModHideList* hide_list) noexcept { hide_list_ = hide_list; }

    [[nodiscard]] std::uint64_t hits() const noexcept {
        return hits_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] std::uint64_t copies() const noexcept {
        return copies_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] std::uint64_t copied_bytes() const noexcept {
        return copied_bytes_.load(std::memory_order_relaxed);
    }

    [[nodiscard]] bool read_file(std::string_view path,
                                 std::vector<std::uint8_t>& out) override {
        if (is_hidden(path)) {
            out.clear();
            return false;
        }
        return read_impl(path, out, [&](std::vector<std::uint8_t>& buf) {
            return inner_.read_file(path, buf);
        });
    }

    [[nodiscard]] bool read_text(std::string_view path, std::string& out) override {
        if (is_hidden(path)) {
            out.clear();
            return false;
        }
        return read_impl(path, out, [&](std::string& buf) {
            return inner_.read_text(path, buf);
        });
    }

    [[nodiscard]] bool write_file(std::string_view path,
                                  std::span<const std::uint8_t> data) override {
        return inner_.write_file(path, data);
    }

    [[nodiscard]] bool remove_file(std::string_view path) override {
        return inner_.remove_file(path);
    }

    [[nodiscard]] bool list_dir(std::string_view path,
                                std::vector<VfsEntry>& out) override {
        if (!inner_.list_dir(path, out)) return false;
        if (hide_list_ != nullptr) {
            const auto norm_dir = normalize_path(path);
            const std::string prefix = (norm_dir && !norm_dir->empty()) ? (*norm_dir + "/") : std::string();
            out.erase(std::remove_if(out.begin(), out.end(), [&](const VfsEntry& e) {
                return hide_list_->is_hidden_path(prefix + e.name);
            }), out.end());
        }
        return true;
    }

    [[nodiscard]] bool is_file(std::string_view path) override {
        return !is_hidden(path) && inner_.is_file(path);
    }

    [[nodiscard]] bool find_entry(std::string_view path, VfsEntry& out) override {
        if (is_hidden(path)) return false;
        return inner_.find_entry(path, out);
    }

    [[nodiscard]] bool is_dir(std::string_view path) override {
        return inner_.is_dir(path);
    }

    [[nodiscard]] bool make_dir(std::string_view path) override {
        return inner_.make_dir(path);
    }

    [[nodiscard]] bool remove_dir(std::string_view path) override {
        return inner_.remove_dir(path);
    }

    [[nodiscard]] bool rename_file(std::string_view from, std::string_view to) override {
        return inner_.rename_file(from, to);
    }

    [[nodiscard]] bool file_size(std::string_view path, std::uint64_t& size) override {
        if (is_hidden(path)) return false;
        return inner_.file_size(path, size);
    }

    [[nodiscard]] bool file_stamp(std::string_view path,
                                  std::uint64_t& size,
                                  std::int64_t& mtime_ms) override {
        if (is_hidden(path)) return false;
        return inner_.file_stamp(path, size, mtime_ms);
    }

    [[nodiscard]] static std::uint64_t disk_usage(const std::filesystem::path& cache_root) {
        std::error_code ec;
        if (!std::filesystem::exists(cache_root, ec) || ec) return 0U;
        std::uint64_t total = 0U;
        std::filesystem::recursive_directory_iterator it(
            cache_root, std::filesystem::directory_options::skip_permission_denied, ec);
        if (ec) return 0U;
        for (const std::filesystem::recursive_directory_iterator end; it != end; it.increment(ec)) {
            if (ec) break;
            std::error_code fe;
            if (it->is_regular_file(fe) && !fe) {
                const std::uint64_t sz = it->file_size(fe);
                if (!fe) total += sz;
            }
        }
        return total;
    }

    [[nodiscard]] static bool clear(const std::filesystem::path& cache_root) {
        std::error_code ec;
        if (!std::filesystem::exists(cache_root, ec)) return !ec;
        if (!std::filesystem::is_directory(cache_root, ec) || ec) {
            return std::filesystem::remove(cache_root, ec) && !ec;
        }
        bool ok = true;
        for (std::filesystem::directory_iterator it(cache_root, ec), end;
             !ec && it != end; it.increment(ec)) {
            std::error_code rem_ec;
            std::filesystem::remove_all(it->path(), rem_ec);
            if (rem_ec) ok = false;
        }
        return ok && !ec;
    }

private:
    struct Stamp {
        std::uint64_t size = 0U;
        std::int64_t mtime_ms = 0;
    };

    [[nodiscard]] bool is_hidden(std::string_view path) const {
        return hide_list_ != nullptr && hide_list_->is_hidden_path(path);
    }

    template <typename Out, typename ReadInner>
    bool read_impl(std::string_view path, Out& out, ReadInner&& read_inner) {
        out.clear();
        const auto norm = normalize_path(path);
        if (!norm || norm->empty()) return false;

        std::uint64_t size = 0U;
        std::int64_t mtime_ms = 0;
        if (!inner_.file_stamp(path, size, mtime_ms)) return false;

        if (*norm != "manifest.tsv") {
            bool stamp_matches = false;
            {
                const std::lock_guard<std::mutex> lock(mu_);
                const auto it = manifest_.find(*norm);
                stamp_matches = (it != manifest_.end() && it->second.size == size &&
                                 it->second.mtime_ms == mtime_ms);
            }
            if (stamp_matches) {
                const std::filesystem::path dst = local_path(cache_root_, *norm);
                std::error_code ec;
                if (std::filesystem::is_regular_file(dst, ec) && !ec &&
                    std::filesystem::file_size(dst, ec) == size && !ec &&
                    read_local_file(dst, size, out)) {
                    hits_.fetch_add(1U, std::memory_order_relaxed);
                    return true;
                }
                out.clear();
            }
        }

        if (!read_inner(out)) {
            out.clear();
            return false;
        }

        if (*norm != "manifest.tsv" && static_cast<std::uint64_t>(out.size()) == size) {
            store_copy(*norm, size, mtime_ms, out.data(), out.size());
        }
        return true;
    }

    void load_manifest() {
        std::ifstream in(cache_root_ / "manifest.tsv", std::ios::binary);
        if (!in.is_open()) return;
        std::string line;
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.empty()) continue;
            const std::size_t t1 = line.find('\t');
            if (t1 == std::string::npos) continue;
            const std::size_t t2 = line.find('\t', t1 + 1U);
            if (t2 == std::string::npos || line.find('\t', t2 + 1U) != std::string::npos) continue;
            const std::string_view path_sv(line.data(), t1);
            const std::string_view size_sv(line.data() + t1 + 1U, t2 - (t1 + 1U));
            const std::string_view mtime_sv(line.data() + t2 + 1U, line.size() - (t2 + 1U));
            const auto norm = normalize_path(path_sv);
            if (!norm || norm->empty() || *norm == "manifest.tsv") continue;
            std::uint64_t size = 0U;
            const auto [sptr, sec] =
                std::from_chars(size_sv.data(), size_sv.data() + size_sv.size(), size);
            if (sec != std::errc{} || sptr != size_sv.data() + size_sv.size()) continue;
            std::int64_t mtime_ms = 0;
            const auto [mptr, mec] =
                std::from_chars(mtime_sv.data(), mtime_sv.data() + mtime_sv.size(), mtime_ms);
            if (mec != std::errc{} || mptr != mtime_sv.data() + mtime_sv.size()) continue;
            manifest_[*norm] = Stamp{size, mtime_ms};
        }
    }

    void store_copy(const std::string& norm,
                    std::uint64_t size,
                    std::int64_t mtime_ms,
                    const void* data,
                    std::size_t byte_count) {
        const std::lock_guard<std::mutex> copy_lock(copy_mu_);
        const std::filesystem::path dst = local_path(cache_root_, norm);
        {
            const std::lock_guard<std::mutex> lock(mu_);
            const auto it = manifest_.find(norm);
            if (it != manifest_.end() && it->second.size == size &&
                it->second.mtime_ms == mtime_ms) {
                std::error_code ec;
                if (std::filesystem::is_regular_file(dst, ec) && !ec &&
                    std::filesystem::file_size(dst, ec) == size && !ec) {
                    return;
                }
            }
        }
        std::error_code ec;
        std::filesystem::create_directories(dst.parent_path(), ec);
        if (ec) return;
        std::filesystem::path tmp = dst;
        tmp += ".tmp";
        {
            std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
            if (!ofs.is_open()) return;
            if (byte_count > 0U) {
                if (byte_count > static_cast<std::size_t>(std::numeric_limits<std::streamsize>::max())) {
                    ofs.close();
                    std::filesystem::remove(tmp, ec);
                    return;
                }
                ofs.write(static_cast<const char*>(data), static_cast<std::streamsize>(byte_count));
            }
            ofs.flush();
            if (!ofs.good()) {
                ofs.close();
                std::filesystem::remove(tmp, ec);
                return;
            }
        }
        std::filesystem::rename(tmp, dst, ec);
        if (ec) {
            std::filesystem::remove(tmp, ec);
            return;
        }
        {
            const std::lock_guard<std::mutex> lock(mu_);
            std::ofstream mfs(cache_root_ / "manifest.tsv", std::ios::binary | std::ios::app);
            if (!mfs.is_open()) return;
            mfs << norm << '\t' << size << '\t' << mtime_ms << '\n';
            mfs.flush();
            if (!mfs.good()) return;
            manifest_[norm] = Stamp{size, mtime_ms};
        }
        copies_.fetch_add(1U, std::memory_order_relaxed);
        copied_bytes_.fetch_add(static_cast<std::uint64_t>(byte_count), std::memory_order_relaxed);
    }

    template <typename Out>
    static bool read_local_file(const std::filesystem::path& path,
                                std::uint64_t expected_size,
                                Out& out) {
        if (expected_size > static_cast<std::uint64_t>(std::numeric_limits<std::streamsize>::max())) {
            return false;
        }
        std::ifstream in(path, std::ios::binary | std::ios::ate);
        if (!in.is_open()) return false;
        const std::ifstream::pos_type end_pos = in.tellg();
        if (end_pos < 0 || static_cast<std::uint64_t>(end_pos) != expected_size) return false;
        in.seekg(0, std::ios::beg);
        if (!in) return false;
        out.resize(static_cast<std::size_t>(expected_size));
        if (expected_size > 0U) {
            in.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(expected_size));
            if (!in || static_cast<std::uint64_t>(in.gcount()) != expected_size) {
                out.clear();
                return false;
            }
        }
        return true;
    }

    static std::filesystem::path local_path(const std::filesystem::path& root,
                                            std::string_view norm) {
        std::filesystem::path p = root;
        std::size_t pos = 0U;
        while (pos < norm.size()) {
            const std::size_t slash = norm.find('/', pos);
            const std::string_view comp =
                (slash == std::string_view::npos) ? norm.substr(pos) : norm.substr(pos, slash - pos);
            if (!comp.empty()) p /= comp;
            if (slash == std::string_view::npos) break;
            pos = slash + 1U;
        }
        return p;
    }

    Vfs& inner_;
    std::filesystem::path cache_root_;
    const ModHideList* hide_list_ = nullptr;
    std::mutex mu_;
    std::mutex copy_mu_;
    std::unordered_map<std::string, Stamp> manifest_;
    std::atomic<std::uint64_t> hits_{0U};
    std::atomic<std::uint64_t> copies_{0U};
    std::atomic<std::uint64_t> copied_bytes_{0U};
};

}  // namespace obs::platform
