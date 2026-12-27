// How the game's `.sav` files are written (`obs::platform::SaveWrites`).
//
// The game empties a save before it writes the new one. Here the new one is written to `<name>.sav.obs_tmp` and
// takes the place of the old one only when it is closed, complete and on the disk. So neither a full disk nor a game
// that ends in the middle can damage a save. The version before becomes `.bak1` (older: `.bak2`, `.bak3`).

#pragma once

#include <atomic>
#include <cctype>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>

#ifndef _WIN32
#include <fcntl.h>
#include <unistd.h>
#endif

namespace obs::platform {

class SaveWrites {
public:
    static constexpr const char* kUnfinished = ".obs_tmp";

    std::atomic<bool> keep_backups{true};
    // On a game thread, after the old save was kept because the new one could not be written.
    std::function<void(const std::string& file_name)> on_failed;

    [[nodiscard]] static bool is_save(const std::string& path) {
        return lower(std::filesystem::path(path).extension().string()) == ".sav";
    }

    // Our own files beside the saves: the game lists every file there.
    [[nodiscard]] static bool is_own_file(const std::string& name) {
        const std::string n = lower(name);
        return n.find(".sav.bak") != std::string::npos || n.ends_with(kUnfinished);
    }

    [[nodiscard]] static std::filesystem::path backup_path(const std::filesystem::path& target, int index) {
        std::filesystem::path p = target;
        p += ".bak" + std::to_string(index);
        return p;
    }

    // Like `fopen`, for any file. `mode` is one of `fopen`'s.
    [[nodiscard]] std::FILE* open(const std::string& path, const std::string& mode) {
        if (mode.find_first_of("wa+") == std::string::npos || !is_save(path)) return std::fopen(path.c_str(), mode.c_str());
        std::unique_lock<std::mutex> lock(mu_);
        for (const auto& [_, w] : open_) {
            if (w.path == path) {
                errno = EBUSY;
                return nullptr;
            }
        }
        const std::string tmp = path + kUnfinished;
        std::error_code ec;
        make_room(path);
        if (mode[0] != 'w') {  // changes the old content: a copy of it
            if (std::filesystem::is_regular_file(path, ec)) {
                if (!std::filesystem::copy_file(path, tmp, std::filesystem::copy_options::overwrite_existing, ec)) {
                    std::filesystem::remove(tmp, ec);
                    lock.unlock();  // whoever is told may ask `busy`
                    report(path);
                    errno = ENOSPC;
                    return nullptr;
                }
            } else if (mode[0] == 'r') {
                errno = ENOENT;
                return nullptr;
            }
        }
        std::FILE* const fp = std::fopen(tmp.c_str(), mode.c_str());
        if (fp != nullptr) open_[fp] = {path, false};
        return fp;
    }

    // A write to `fp` did not go through. The save it belongs to will not take the place of the old one.
    void failed(std::FILE* fp) {
        std::lock_guard<std::mutex> lock(mu_);
        if (const auto it = open_.find(fp); it != open_.end()) it->second.failed = true;
    }

    // Like `fclose`, for any file. A save that is not `finished` is thrown away. False: it was not stored.
    bool close(std::FILE* fp, bool finished = true) {
        std::unique_lock<std::mutex> lock(mu_);
        const auto it = open_.find(fp);
        if (it == open_.end()) return std::fclose(fp) == 0;
        const std::string path = it->second.path;
        const std::filesystem::path tmp = path + kUnfinished;
        bool ok = finished && !it->second.failed && std::ferror(fp) == 0;
        if (std::fflush(fp) != 0) ok = false;
#ifndef _WIN32
        if (ok && ::fsync(::fileno(fp)) != 0 && errno != EINVAL) ok = false;
#endif
        if (std::fclose(fp) != 0) ok = false;
        open_.erase(it);
        std::error_code ec;
        if (ok) {
            if (keep_backups.load()) keep_old(path);
            std::filesystem::rename(tmp, path, ec);
            ok = !ec;
            sync_directory(path);
        }
        if (!ok) {
            std::filesystem::remove(tmp, ec);
            lock.unlock();
            if (finished) report(path);
        }
        return ok;
    }

    // The game deletes a file. A save stays as a backup, which the launcher can bring back.
    void keep_before_delete(const std::string& path) {
        if (!is_save(path) || !keep_backups.load()) return;
        std::lock_guard<std::mutex> lock(mu_);
        keep_old(path);
    }

    // Whether the game is writing a save right now.
    [[nodiscard]] bool busy() const {
        std::lock_guard<std::mutex> lock(mu_);
        return !open_.empty();
    }

    // What a game that was killed in the middle of a save left behind.
    static void remove_unfinished(const std::filesystem::path& dir) {
        std::error_code ec;
        std::vector<std::filesystem::path> old;
        for (std::filesystem::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
            const std::string name = lower(it->path().filename().string());
            if (name.ends_with(std::string(".sav") + kUnfinished) || name.ends_with(".sav.bak_tmp")) old.push_back(it->path());
        }
        for (const auto& p : old) std::filesystem::remove(p, ec);
    }

private:
    struct Write {
        std::string path;
        bool failed = false;
    };

    [[nodiscard]] static std::string lower(std::string s) {
        for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return s;
    }

    void report(const std::string& path) const {
        if (on_failed) on_failed(std::filesystem::path(path).filename().string());
    }

    // The oldest backup goes away with this save anyway: before it, if the disk is nearly full.
    void make_room(const std::string& path) const {
        std::error_code ec;
        const std::uintmax_t size = std::filesystem::file_size(path, ec);
        if (ec) return;
        const auto space = std::filesystem::space(std::filesystem::path(path).parent_path(), ec);
        if (!ec && space.available < size + size / 2U + (1U << 20U)) std::filesystem::remove(backup_path(path, 3), ec);
    }

    // `path` also becomes `.bak1`. It stays where it is until the new one replaces it.
    static void keep_old(const std::filesystem::path& path) {
        std::error_code ec;
        if (!std::filesystem::is_regular_file(path, ec) || std::filesystem::file_size(path, ec) == 0U) return;
        int free_slot = 1;  // up to the first gap: nothing older is lost without need
        while (free_slot < 3 && std::filesystem::exists(backup_path(path, free_slot), ec)) ++free_slot;
        // The new backup first, under another name: without it, the older ones stay as they are.
        std::filesystem::path fresh = path;
        fresh += ".bak_tmp";
        std::filesystem::remove(fresh, ec);
        std::filesystem::create_hard_link(path, fresh, ec);
        if (ec && !std::filesystem::copy_file(path, fresh, ec)) {
            std::filesystem::remove(fresh, ec);
            return;
        }
        for (int i = free_slot; i > 1; --i) {
            std::filesystem::rename(backup_path(path, i - 1), backup_path(path, i), ec);
            if (ec) {
                std::filesystem::remove(fresh, ec);
                return;
            }
        }
        std::filesystem::rename(fresh, backup_path(path, 1), ec);
        if (ec) std::filesystem::remove(fresh, ec);
    }

    static void sync_directory(const std::filesystem::path& path) {
#ifndef _WIN32
        const int fd = ::open(path.parent_path().c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) return;
        (void)::fsync(fd);
        (void)::close(fd);  // NOLINT
#else
        (void)path;
#endif
    }

    mutable std::mutex mu_;
    std::unordered_map<std::FILE*, Write> open_;
};

}  // namespace obs::platform
