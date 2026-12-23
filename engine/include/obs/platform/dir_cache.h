// Finds a file of a folder by its name in any case, as Windows does, without reading the folder again
// each time. The game looks for every script in its documents folder before its archives.
//
// One `stat` tells whether a remembered folder is still current. It is not repeated for a quarter of a
// second, unless the game itself made or removed a file (`changed`). File times move in steps of some
// milliseconds, so a listing taken within two seconds of a change is used once and not remembered.

#pragma once

#include <chrono>
#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <vector>

namespace obs::platform {

class DirCache {
public:
    // The name as it is on disk: `name` itself if it exists, else one that differs only in case.
    // Empty if there is none.
    [[nodiscard]] std::string find(const std::string& dir, std::string_view name) {
        const std::lock_guard<std::mutex> lock(mu_);
        Listing& l = dirs_[dir];
        const auto now = std::chrono::steady_clock::now();
        if (l.settled && now - l.checked < std::chrono::milliseconds(250)) return pick(l, name);
        std::error_code ec;
        const auto written = std::filesystem::last_write_time(dir, ec);
        if (ec) {
            l = {};
            return {};
        }
        l.checked = now;
        if (!l.settled || l.written != written) {
            l.names.clear();
            for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
                std::string entry = it->path().filename().string();
                l.names[lower(entry)].push_back(std::move(entry));
            }
            l.written = written;
            const auto age = std::filesystem::file_time_type::clock::now() - written;
            l.settled = !ec && age > std::chrono::seconds(2);
        }
        return pick(l, name);
    }

    // The next look at every folder asks the file system again.
    void changed() {
        const std::lock_guard<std::mutex> lock(mu_);
        for (auto& [dir, listing] : dirs_) listing.checked = {};
    }

private:
    struct Listing {
        std::chrono::steady_clock::time_point checked{};
        std::filesystem::file_time_type written{};
        bool settled = false;
        std::unordered_map<std::string, std::vector<std::string>> names;  // by lower-case name
    };

    [[nodiscard]] static std::string pick(const Listing& l, std::string_view name) {
        const auto it = l.names.find(lower(name));
        if (it == l.names.end()) return {};
        for (const std::string& entry : it->second) {
            if (entry == name) return entry;
        }
        return it->second.front();
    }

    [[nodiscard]] static std::string lower(std::string_view s) {
        std::string out(s);
        for (char& c : out) {
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        }
        return out;
    }

    std::mutex mu_;
    std::unordered_map<std::string, Listing> dirs_;
};

}  // namespace obs::platform
