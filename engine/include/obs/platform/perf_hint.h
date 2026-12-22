// Android ADPF performance-hint session wrapper (API 33+) with thread-priority fallback
// for API 29-32 (ported from OpenWSE2 `platform/android/perf_hint.h`).
//
// Loaded dynamically via dlopen/dlsym on Android so `minSdk 29` builds cleanly.
// On non-Android hosts, inline no-op stand-ins allow unconditional calls without `#ifdef`.

#pragma once

#include <cstdint>
#include <memory>
#include <vector>

namespace obs::platform::android_perf {

#ifdef __ANDROID__

class PerformanceHintSession {
public:
    [[nodiscard]] static std::unique_ptr<PerformanceHintSession> create(
        std::int64_t target_frame_ns);

    ~PerformanceHintSession();
    PerformanceHintSession(const PerformanceHintSession&) = delete;
    PerformanceHintSession& operator=(const PerformanceHintSession&) = delete;

    void report_actual(std::int64_t work_ns) noexcept;
    void update_target(std::int64_t target_frame_ns) noexcept;
    bool add_current_thread();

private:
    PerformanceHintSession(void* session, std::int32_t initial_tid, std::int64_t target_ns);

    void* session_ = nullptr;
    std::vector<std::int32_t> tids_;
    std::int64_t target_ns_ = 0;
};

bool raise_current_thread_priority() noexcept;

#else

class PerformanceHintSession {
public:
    [[nodiscard]] static std::unique_ptr<PerformanceHintSession> create(
        std::int64_t /*target_frame_ns*/) {
        return nullptr;
    }

    ~PerformanceHintSession() = default;
    PerformanceHintSession(const PerformanceHintSession&) = delete;
    PerformanceHintSession& operator=(const PerformanceHintSession&) = delete;

    void report_actual(std::int64_t /*work_ns*/) noexcept {}
    void update_target(std::int64_t /*target_frame_ns*/) noexcept {}
    bool add_current_thread() noexcept { return false; }

private:
    PerformanceHintSession() = default;
};

inline bool raise_current_thread_priority() noexcept { return false; }

#endif

}  // namespace obs::platform::android_perf
