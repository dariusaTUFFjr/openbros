// Measures which of the game's scripts take the time. Every 2 ms it reads the list of the script functions that are
// running, as the script engine's own `sq_stackinfos` (0x588fb0 in GOG 1.5.2.3) does, but from outside of the game.
// Only runs if `<dir>` exists. Writes `<dir>/scripts.txt`: `N <id> <function>\t<file>` once per function, and
// `<ms> <id> <id> ...` with the innermost function first.
#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <utility>
#include <vector>

namespace obs::platform {

class ScriptSampler {
public:
    // Copies guest memory. False if it is not there: the game goes on while its lists are read.
    using Read = std::function<bool(std::uint32_t addr, void* out, std::size_t size)>;

    static constexpr std::uint32_t kEngine = 0x00666A48U;  // GOG 1.5.1.8 and 1.5.2.3
    static constexpr std::uint32_t kFrameSize = 0x2CU;
    static constexpr std::uint32_t kClosure = 0x08000100U;
    static constexpr std::uint32_t kNativeClosure = 0x08000200U;
    static constexpr std::uint32_t kString = 0x08000010U;

    static std::unique_ptr<ScriptSampler> start_if_wanted(const std::string& dir, Read read) {
        struct stat st {};
        if (::stat(dir.c_str(), &st) != 0 || !S_ISDIR(st.st_mode) || !read) return nullptr;
        return std::unique_ptr<ScriptSampler>(new ScriptSampler(dir, std::move(read)));
    }
    ~ScriptSampler() {
        stop_.store(true, std::memory_order_release);
        thread_.join();
    }
    ScriptSampler(const ScriptSampler&) = delete;
    ScriptSampler& operator=(const ScriptSampler&) = delete;

    // The running functions as `<function>\t<file>`, the innermost first. Empty while no script runs.
    [[nodiscard]] static std::vector<std::string> running(const Read& read) {
        constexpr std::uint32_t kMost = 48U;
        std::uint32_t engine = 0U, vm = 0U;
        std::array<std::uint32_t, 2> list{};  // where it is, and how many are in it
        if (!read(kEngine, &engine, 4U) || engine == 0U || !read(engine + 0x38U, &vm, 4U) || vm == 0U ||
            !read(vm + 0x60U, list.data(), 8U) || list[0] == 0U || list[1] == 0U || list[1] > 4096U) {
            return {};
        }
        const std::uint32_t count = list[1] < kMost ? list[1] : kMost;
        std::vector<std::uint8_t> frames(count * kFrameSize);
        if (!read(list[0] + (list[1] - count) * kFrameSize, frames.data(), frames.size())) return {};
        std::vector<std::string> out;
        for (std::uint32_t i = count; i-- > 0U;) {
            std::array<std::uint32_t, 2> closure{};
            std::memcpy(closure.data(), &frames[i * kFrameSize + 8U], 8U);
            std::array<std::uint32_t, 2> name{};
            std::array<std::uint32_t, 4> about{};  // the file and the name, each with its type
            std::uint32_t function = 0U;
            if (closure[0] == kNativeClosure && read(closure[1] + 0x38U, name.data(), 8U)) {
                out.push_back(text(read, name[0], name[1]) + "\t(game)");
            } else if (closure[0] == kClosure && read(closure[1] + 0x20U, &function, 4U) &&
                       read(function + 0x18U, about.data(), 16U)) {
                out.push_back(text(read, about[2], about[3]) + "\t" + text(read, about[0], about[1]));
            }
        }
        return out;
    }

private:
    ScriptSampler(std::string dir, Read read) : dir_(std::move(dir)), read_(std::move(read)) {
        thread_ = std::thread([this] { run(); });
    }

    [[nodiscard]] static std::string text(const Read& read, std::uint32_t type, std::uint32_t at) {
        std::array<char, 96> s{};
        if (type != kString || (!read(at + 0x1CU, s.data(), s.size() - 1U) && !read(at + 0x1CU, s.data(), 16U))) return "?";
        std::string out(s.data());
        for (char& c : out) {
            if (static_cast<unsigned char>(c) < 0x20U) c = ' ';
        }
        return out.empty() ? "?" : out;
    }

    void run() {
        std::FILE* out = std::fopen((dir_ + "/scripts.txt").c_str(), "wb");
        if (out == nullptr) return;
        std::map<std::string, std::size_t> ids;
        for (std::uint32_t tick = 0U; !stop_.load(std::memory_order_acquire); ++tick) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            const std::vector<std::string> names = running(read_);
            if (!names.empty()) {
                std::string line = std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(
                                                      std::chrono::system_clock::now().time_since_epoch())
                                                      .count());
                for (const std::string& name : names) {
                    const auto [it, is_new] = ids.try_emplace(name, ids.size());
                    if (is_new) (void)std::fprintf(out, "N %zu %s\n", it->second, name.c_str());
                    line += ' ' + std::to_string(it->second);
                }
                (void)std::fprintf(out, "%s\n", line.c_str());
            }
            if (tick % 500U == 499U) (void)std::fflush(out);
        }
        (void)std::fclose(out);
    }

    std::string dir_;
    Read read_;
    std::atomic<bool> stop_{false};
    std::thread thread_;
};

}  // namespace obs::platform
