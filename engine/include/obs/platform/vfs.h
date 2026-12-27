// Names of files as Windows treats them, and the mods that the player switched off: the game does not see those, and
// nothing of them is moved or deleted.

#pragma once

#include <algorithm>
#include <cstddef>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace obs::platform {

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

}  // namespace obs::platform
