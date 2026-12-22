// Deterministic Session Record & Replay (`obs::recomp::shim`, ported from OpenWSE2 `session_replay.h`).
//
// Records live inputs plus non-deterministic clock (`QueryPerformanceCounter`, `GetTickCount`,
// `timeGetTime`) and RNG responses into a compact binary stream, and replays them identically
// for repeatable benchmarking and crash reproduction. Zero overhead when `SessionMode::off`.

#pragma once

#include <atomic>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace obs::recomp::shim {

enum class SessionMode : std::uint8_t {
    off = 0,
    record = 1,
    replay = 2,
};

enum class SessionEventTag : std::uint8_t {
    qpc = 1,
    tick32 = 2,
    time_get_time = 3,
    rtl_random = 4,
    frame_mark = 5,
    input_key = 6,
    input_mouse_abs = 7,
    input_mouse_btn = 8,
    input_mouse_wheel = 9,
};

struct SessionInputEvent {
    SessionEventTag tag = SessionEventTag::frame_mark;
    std::int32_t a = 0;
    std::int32_t b = 0;
    float fx = 0.0f;
    float fy = 0.0f;
};

class SessionLog {
public:
    static constexpr char kMagic[8] = {'O', 'B', 'S', '1', 'R', 'P', 'L', '1'};

    [[nodiscard]] SessionMode mode() const noexcept {
        return static_cast<SessionMode>(mode_.load(std::memory_order_relaxed));
    }

    [[nodiscard]] bool active() const noexcept {
        return mode_.load(std::memory_order_relaxed) != static_cast<std::uint8_t>(SessionMode::off);
    }

    bool start_record(const std::string& path) {
        std::lock_guard<std::mutex> lock(mu_);
        reset_locked();
        out_.open(path, std::ios::binary | std::ios::trunc);
        if (!out_) return false;
        out_.write(kMagic, sizeof(kMagic));
        const std::uint32_t version = 1U;
        out_.write(reinterpret_cast<const char*>(&version), sizeof(version));
        mode_.store(static_cast<std::uint8_t>(SessionMode::record), std::memory_order_release);
        return static_cast<bool>(out_);
    }

    bool start_replay(const std::string& path) {
        std::lock_guard<std::mutex> lock(mu_);
        reset_locked();
        std::ifstream in(path, std::ios::binary);
        if (!in) return false;
        char magic[8]{};
        std::uint32_t version = 0U;
        if (!in.read(magic, sizeof(magic)) || std::memcmp(magic, kMagic, sizeof(magic)) != 0 ||
            !in.read(reinterpret_cast<char*>(&version), sizeof(version)) || version != 1U) {
            return false;
        }
        while (in.peek() != std::char_traits<char>::eof()) {
            std::uint8_t raw_tag = 0U;
            if (!in.read(reinterpret_cast<char*>(&raw_tag), 1)) break;
            const auto tag = static_cast<SessionEventTag>(raw_tag);
            switch (tag) {
                case SessionEventTag::qpc: {
                    std::int64_t v = 0;
                    if (!in.read(reinterpret_cast<char*>(&v), sizeof(v))) return false;
                    qpc_vals_.push_back(v);
                    break;
                }
                case SessionEventTag::tick32: {
                    std::uint32_t v = 0U;
                    if (!in.read(reinterpret_cast<char*>(&v), sizeof(v))) return false;
                    tick32_vals_.push_back(v);
                    break;
                }
                case SessionEventTag::time_get_time: {
                    std::uint32_t v = 0U;
                    if (!in.read(reinterpret_cast<char*>(&v), sizeof(v))) return false;
                    tgt_vals_.push_back(v);
                    break;
                }
                case SessionEventTag::rtl_random: {
                    std::uint32_t n = 0U;
                    if (!in.read(reinterpret_cast<char*>(&n), sizeof(n)) || n > (4U << 20U)) return false;
                    std::vector<std::uint8_t> chunk(n);
                    if (n > 0U && !in.read(reinterpret_cast<char*>(chunk.data()),
                                           static_cast<std::streamsize>(n))) {
                        return false;
                    }
                    random_chunks_.push_back(std::move(chunk));
                    break;
                }
                case SessionEventTag::frame_mark: {
                    std::uint64_t frame = 0U;
                    if (!in.read(reinterpret_cast<char*>(&frame), sizeof(frame))) return false;
                    replay_frames_.push_back({frame, {}});
                    break;
                }
                case SessionEventTag::input_key:
                case SessionEventTag::input_mouse_abs:
                case SessionEventTag::input_mouse_btn:
                case SessionEventTag::input_mouse_wheel: {
                    SessionInputEvent ev{};
                    ev.tag = tag;
                    if (!in.read(reinterpret_cast<char*>(&ev.a), sizeof(ev.a)) ||
                        !in.read(reinterpret_cast<char*>(&ev.b), sizeof(ev.b)) ||
                        !in.read(reinterpret_cast<char*>(&ev.fx), sizeof(ev.fx)) ||
                        !in.read(reinterpret_cast<char*>(&ev.fy), sizeof(ev.fy))) {
                        return false;
                    }
                    if (replay_frames_.empty()) replay_frames_.push_back({0U, {}});
                    replay_frames_.back().second.push_back(ev);
                    break;
                }
                default:
                    return false;
            }
        }
        mode_.store(static_cast<std::uint8_t>(SessionMode::replay), std::memory_order_release);
        return true;
    }

    void stop() {
        std::lock_guard<std::mutex> lock(mu_);
        reset_locked();
    }

    void on_qpc(std::int64_t& value) {
        if (!active()) return;
        std::lock_guard<std::mutex> lock(mu_);
        if (mode() == SessionMode::record) {
            write_pod(SessionEventTag::qpc, value);
        } else if (mode() == SessionMode::replay && qpc_idx_ < qpc_vals_.size()) {
            value = qpc_vals_[qpc_idx_++];
        }
    }

    void on_tick32(std::uint32_t& value) {
        if (!active()) return;
        std::lock_guard<std::mutex> lock(mu_);
        if (mode() == SessionMode::record) {
            write_pod(SessionEventTag::tick32, value);
        } else if (mode() == SessionMode::replay && tick32_idx_ < tick32_vals_.size()) {
            value = tick32_vals_[tick32_idx_++];
        }
    }

    void on_time_get_time(std::uint32_t& value) {
        if (!active()) return;
        std::lock_guard<std::mutex> lock(mu_);
        if (mode() == SessionMode::record) {
            write_pod(SessionEventTag::time_get_time, value);
        } else if (mode() == SessionMode::replay && tgt_idx_ < tgt_vals_.size()) {
            value = tgt_vals_[tgt_idx_++];
        }
    }

    void record_frame_mark(std::uint64_t frame_index) {
        if (mode() != SessionMode::record) return;
        std::lock_guard<std::mutex> lock(mu_);
        write_pod(SessionEventTag::frame_mark, frame_index);
    }

    void record_input(const SessionInputEvent& ev) {
        if (mode() != SessionMode::record) return;
        std::lock_guard<std::mutex> lock(mu_);
        const auto raw = static_cast<std::uint8_t>(ev.tag);
        out_.write(reinterpret_cast<const char*>(&raw), 1);
        out_.write(reinterpret_cast<const char*>(&ev.a), sizeof(ev.a));
        out_.write(reinterpret_cast<const char*>(&ev.b), sizeof(ev.b));
        out_.write(reinterpret_cast<const char*>(&ev.fx), sizeof(ev.fx));
        out_.write(reinterpret_cast<const char*>(&ev.fy), sizeof(ev.fy));
    }

    [[nodiscard]] std::vector<SessionInputEvent> pop_replay_frame() {
        std::lock_guard<std::mutex> lock(mu_);
        if (mode() != SessionMode::replay || frame_idx_ >= replay_frames_.size()) return {};
        return replay_frames_[frame_idx_++].second;
    }

    [[nodiscard]] std::size_t replay_frame_count() const {
        std::lock_guard<std::mutex> lock(mu_);
        return replay_frames_.size();
    }

private:
    template <typename T>
    void write_pod(SessionEventTag tag, const T& v) {
        const auto raw = static_cast<std::uint8_t>(tag);
        out_.write(reinterpret_cast<const char*>(&raw), 1);
        out_.write(reinterpret_cast<const char*>(&v), sizeof(v));
    }

    void reset_locked() {
        mode_.store(static_cast<std::uint8_t>(SessionMode::off), std::memory_order_release);
        if (out_.is_open()) {
            out_.flush();
            out_.close();
        }
        qpc_vals_.clear();
        tick32_vals_.clear();
        tgt_vals_.clear();
        random_chunks_.clear();
        replay_frames_.clear();
        qpc_idx_ = tick32_idx_ = tgt_idx_ = frame_idx_ = 0U;
    }

    mutable std::mutex mu_;
    std::atomic<std::uint8_t> mode_{0U};
    std::ofstream out_;
    std::vector<std::int64_t> qpc_vals_;
    std::vector<std::uint32_t> tick32_vals_;
    std::vector<std::uint32_t> tgt_vals_;
    std::vector<std::vector<std::uint8_t>> random_chunks_;
    std::vector<std::pair<std::uint64_t, std::vector<SessionInputEvent>>> replay_frames_;
    std::size_t qpc_idx_ = 0U;
    std::size_t tick32_idx_ = 0U;
    std::size_t tgt_idx_ = 0U;
    std::size_t frame_idx_ = 0U;
};

}  // namespace obs::recomp::shim
