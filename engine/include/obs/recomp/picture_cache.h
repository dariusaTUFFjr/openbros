// Keeps the unpacked pixels of the game's large pictures on the phone's storage. The game waits while a picture is
// unpacked, up to 0.8 s for one, and does so again in every run: reading the finished pixels takes a small part of that.
//
// A picture is found by its packed bytes, so one that a mod changed is another picture. What cannot be read back
// in full, or not to the last bit, is unpacked as if it had never been kept.

#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <system_error>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>

#include "obs/platform/perf_hint.h"

namespace obs::recomp {

class PictureCache {
public:
    struct Limits {
        std::uint64_t most = 1536ULL << 20U;       // for all pictures together
        std::uint64_t keep_free = 3072ULL << 20U;  // of the storage, for everything else
        std::size_t smallest = 1U << 20U;          // a smaller picture is unpacked in no time
        std::size_t most_waiting = 96U << 20U;     // memory for pictures that are not written yet
    };

    explicit PictureCache(std::string dir) : PictureCache(std::move(dir), Limits{}) {}
    PictureCache(std::string dir, Limits limits) : dir_(std::move(dir)), limits_(limits) {
        std::error_code ec;
        std::filesystem::create_directories(dir_, ec);
        for (std::filesystem::directory_iterator it(dir_, ec), end; !ec && it != end; it.increment(ec)) {
            std::error_code one;
            if (it->path().extension() == ".part") std::filesystem::remove(it->path(), one);
        }
        writer_ = std::thread([this] { write_all(); });
    }
    // Writes what still waits.
    ~PictureCache() {
        {
            const std::lock_guard<std::mutex> lock(mu_);
            stop_ = true;
        }
        wake_.notify_all();
        writer_.join();
    }
    PictureCache(const PictureCache&) = delete;
    PictureCache& operator=(const PictureCache&) = delete;

    // The name for a picture with these packed bytes, whose pixels were changed as `how` says.
    [[nodiscard]] static std::string name_of(const std::uint8_t* packed, std::size_t size, std::uint32_t how) {
        std::array<char, 64> name{};
        (void)std::snprintf(name.data(), name.size(), "%016llx-%zx-%x", static_cast<unsigned long long>(sum(packed, size)),
                            size, how);
        return name.data();
    }

    [[nodiscard]] bool wants(std::size_t size) const noexcept { return size >= limits_.smallest; }

    // Fills all of `out`. Otherwise false, and `out` may hold anything.
    [[nodiscard]] bool load(const std::string& name, std::uint8_t* out, std::size_t size) const {
        const std::string path = dir_ + "/" + name;
        const File in(std::fopen(path.c_str(), "rb"));
        if (!in) return false;
        (void)std::setvbuf(in.get(), nullptr, _IONBF, 0U);
        std::array<std::uint64_t, 3> head{};
        if (std::fread(head.data(), sizeof(head), 1U, in.get()) != 1U || head[0] != kMagic || head[1] != size ||
            std::fread(out, 1U, size, in.get()) != size || sum(out, size) != head[2]) {
            return false;
        }
        std::error_code ec;
        std::filesystem::last_write_time(path, std::filesystem::file_time_type::clock::now(), ec);  // used: goes last
        const std::lock_guard<std::mutex> lock(mu_);
        used_.insert(name);
        return true;
    }

    // Copies the pixels and writes them later, in another thread.
    void keep(const std::string& name, const std::uint8_t* pixels, std::size_t size) {
        {
            const std::lock_guard<std::mutex> lock(mu_);
            if (full_ || waiting_bytes_ + size > limits_.most_waiting) return;  // perhaps the next time
            waiting_bytes_ += size;
        }
        std::unique_ptr<std::uint8_t[]> copy(new (std::nothrow) std::uint8_t[size]);
        if (copy) std::memcpy(copy.get(), pixels, size);
        {
            const std::lock_guard<std::mutex> lock(mu_);
            if (copy) {
                waiting_.push_back({name, std::move(copy), size});
            } else {
                waiting_bytes_ -= size;
            }
        }
        wake_.notify_all();
    }

private:
    static constexpr std::uint64_t kMagic = 0x3130584950534F42ULL;  // "BOSPIX01"

    struct Close {
        void operator()(std::FILE* f) const noexcept { (void)std::fclose(f); }
    };
    using File = std::unique_ptr<std::FILE, Close>;
    struct Picture {
        std::string name;
        std::unique_ptr<std::uint8_t[]> pixels;
        std::size_t size = 0U;
    };

    // Four sums side by side, so that even 64 MB take only a few milliseconds.
    [[nodiscard]] static std::uint64_t sum(const std::uint8_t* p, std::size_t size) noexcept {
        constexpr std::uint64_t kPrime = 0x9E3779B185EBCA87ULL;
        const auto mix = [](std::uint64_t h, std::uint64_t v) {
            h = (h ^ v) * kPrime;
            return h ^ (h >> 29U);
        };
        std::array<std::uint64_t, 4> h{1U, 2U, 3U, 4U};
        std::size_t at = 0U;
        for (; size - at >= 32U; at += 32U) {
            std::array<std::uint64_t, 4> v{};
            std::memcpy(v.data(), p + at, 32U);
            for (std::size_t i = 0U; i < 4U; ++i) h[i] = mix(h[i], v[i]);
        }
        std::array<std::uint64_t, 4> rest{};
        if (at < size) std::memcpy(rest.data(), p + at, size - at);
        std::uint64_t all = size;
        for (std::size_t i = 0U; i < 4U; ++i) all = mix(mix(all, h[i]), rest[i]);
        return all;
    }

    void write_all() {
        (void)obs::platform::android_perf::lower_current_thread_priority();
        (void)make_room(0U, {});  // the storage may have become scarce since the last time
        for (;;) {
            Picture next;
            {
                std::unique_lock<std::mutex> lock(mu_);
                wake_.wait(lock, [this] { return stop_ || !waiting_.empty(); });
                if (waiting_.empty()) return;
                next = std::move(waiting_.front());
                waiting_.pop_front();
            }
            write(next);
            const std::lock_guard<std::mutex> lock(mu_);
            waiting_bytes_ -= next.size;
        }
    }

    // Under another name until it is complete.
    void write(const Picture& p) {
        std::error_code ec;
        const std::string path = dir_ + "/" + p.name;
        const std::uint64_t bytes = p.size + 3U * sizeof(std::uint64_t);
        if (!make_room(bytes, p.name)) {
            const std::lock_guard<std::mutex> lock(mu_);
            full_ = true;  // what this run needs is all that fits
            return;
        }
        const std::string part = path + ".part";
        const std::array<std::uint64_t, 3> head{kMagic, p.size, sum(p.pixels.get(), p.size)};
        File out(std::fopen(part.c_str(), "wb"));
        if (!out) return;
        bool ok = std::fwrite(head.data(), sizeof(head), 1U, out.get()) == 1U &&
                  std::fwrite(p.pixels.get(), 1U, p.size, out.get()) == p.size;
        ok = std::fclose(out.release()) == 0 && ok;
        if (ok) std::filesystem::rename(part, path, ec);
        if (!ok || ec) {
            std::filesystem::remove(part, ec);
            return;
        }
        const std::lock_guard<std::mutex> lock(mu_);
        used_.insert(p.name);
    }

    // Room for `bytes` more, in place of `replaced` if that is there. Takes away the pictures that were not used for the
    // longest time, but none that this run used: the next one would need it again.
    [[nodiscard]] bool make_room(std::uint64_t bytes, const std::string& replaced) {
        struct Kept {
            std::filesystem::file_time_type when;
            std::filesystem::path path;
            std::uint64_t size = 0U;
        };
        std::error_code ec;
        std::vector<Kept> all;
        std::uint64_t total = 0U;
        for (std::filesystem::directory_iterator it(dir_, ec), end; !ec && it != end; it.increment(ec)) {
            std::error_code one;
            const std::string name = it->path().filename().string();
            const std::uint64_t size = it->file_size(one);
            const auto when = it->last_write_time(one);
            if (one || name == replaced) continue;
            total += size;
            const std::lock_guard<std::mutex> lock(mu_);
            if (!used_.contains(name)) all.push_back({when, it->path(), size});
        }
        const std::filesystem::space_info space = std::filesystem::space(dir_, ec);
        if (ec) return false;
        std::uint64_t free = space.available;
        const auto fits = [&] {
            return total + bytes <= limits_.most && free >= bytes && free - bytes >= limits_.keep_free;
        };
        std::sort(all.begin(), all.end(), [](const Kept& a, const Kept& b) { return a.when < b.when; });
        for (const Kept& old : all) {
            if (fits()) break;
            std::error_code one;
            if (!std::filesystem::remove(old.path, one)) continue;
            total -= old.size;
            free += old.size;
        }
        return fits();
    }

    std::string dir_;
    Limits limits_;
    mutable std::mutex mu_;
    mutable std::unordered_set<std::string> used_;  // in this run
    bool full_ = false;
    std::condition_variable wake_;
    std::deque<Picture> waiting_;
    std::size_t waiting_bytes_ = 0U;
    bool stop_ = false;
    std::thread writer_;
};

}  // namespace obs::recomp
