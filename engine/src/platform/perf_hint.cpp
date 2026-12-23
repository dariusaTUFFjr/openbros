// Android ADPF performance-hint session wrapper & thread-priority fallback
// (ported from OpenWSE2 `platform/android/perf_hint.cpp`).

#include "obs/platform/perf_hint.h"

#ifdef __ANDROID__

#include <dlfcn.h>
#include <sched.h>
#include <sys/resource.h>
#include <sys/types.h>
#include <unistd.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <vector>

namespace obs::platform::android_perf {

namespace {

constexpr std::int64_t kMaxDurationNs = 1000000000LL;

struct APerformanceHintManager;
struct APerformanceHintSession;

using GetManagerFn = APerformanceHintManager* (*)();
using CreateSessionFn = APerformanceHintSession* (*)(APerformanceHintManager*,
                                                     const std::int32_t*,
                                                     std::size_t,
                                                     std::int64_t);
using ReportActualFn = int (*)(APerformanceHintSession*, std::int64_t);
using UpdateTargetFn = int (*)(APerformanceHintSession*, std::int64_t);
using SetThreadsFn = int (*)(APerformanceHintSession*, const std::int32_t*, std::size_t);
using CloseSessionFn = void (*)(APerformanceHintSession*);

struct PerfHintApi {
    void* lib = nullptr;
    GetManagerFn get_manager = nullptr;
    CreateSessionFn create_session = nullptr;
    ReportActualFn report_actual = nullptr;
    UpdateTargetFn update_target = nullptr;
    SetThreadsFn set_threads = nullptr;
    CloseSessionFn close_session = nullptr;
    bool available = false;
};

template <typename Fn>
[[nodiscard]] bool load_symbol(void* lib, const char* name, Fn& out) noexcept {
    out = nullptr;
    if (lib == nullptr) return false;
    void* sym = ::dlsym(lib, name);
    if (sym == nullptr) {
        (void)::dlerror();
        return false;
    }
    static_assert(sizeof(out) == sizeof(sym), "unexpected function pointer size");
    std::memcpy(&out, &sym, sizeof(out));
    return true;
}

[[nodiscard]] const PerfHintApi& get_perf_hint_api() noexcept {
    static const PerfHintApi api = []() noexcept {
        PerfHintApi out{};
        (void)::dlerror();
        out.lib = ::dlopen("libandroid.so", RTLD_NOW | RTLD_LOCAL);
        if (out.lib == nullptr) {
            (void)::dlerror();
            return out;
        }
        if (!load_symbol(out.lib, "APerformanceHint_getManager", out.get_manager) ||
            !load_symbol(out.lib, "APerformanceHint_createSession", out.create_session) ||
            !load_symbol(out.lib, "APerformanceHint_reportActualWorkDuration", out.report_actual) ||
            !load_symbol(out.lib, "APerformanceHint_updateTargetWorkDuration", out.update_target) ||
            !load_symbol(out.lib, "APerformanceHint_closeSession", out.close_session)) {
            ::dlclose(out.lib);
            out = PerfHintApi{};
            return out;
        }
        (void)load_symbol(out.lib, "APerformanceHint_setThreads", out.set_threads);
        out.available = true;
        return out;
    }();
    return api;
}

[[nodiscard]] constexpr std::int64_t clamp_duration_ns(std::int64_t ns) noexcept {
    return ns > kMaxDurationNs ? kMaxDurationNs : ns;
}

}  // namespace

std::unique_ptr<PerformanceHintSession> PerformanceHintSession::create(
    std::int64_t target_frame_ns) {
    if (target_frame_ns <= 0) return nullptr;
    const PerfHintApi& api = get_perf_hint_api();
    if (!api.available) return nullptr;
    APerformanceHintManager* mgr = api.get_manager();
    if (mgr == nullptr) return nullptr;
    const pid_t raw_tid = ::gettid();
    if (raw_tid <= 0) return nullptr;
    const auto tid = static_cast<std::int32_t>(raw_tid);
    const std::int64_t clamped_ns = clamp_duration_ns(target_frame_ns);
    APerformanceHintSession* session = api.create_session(mgr, &tid, 1U, clamped_ns);
    if (session == nullptr) return nullptr;
    return std::unique_ptr<PerformanceHintSession>(new PerformanceHintSession(session, tid, clamped_ns));
}

PerformanceHintSession::PerformanceHintSession(void* session,
                                               std::int32_t initial_tid,
                                               std::int64_t target_ns)
    : session_(session), tids_{initial_tid}, target_ns_(target_ns) {}

PerformanceHintSession::~PerformanceHintSession() {
    if (session_ != nullptr) {
        const PerfHintApi& api = get_perf_hint_api();
        if (api.available && api.close_session != nullptr) {
            api.close_session(static_cast<APerformanceHintSession*>(session_));
        }
        session_ = nullptr;
    }
}

void PerformanceHintSession::report_actual(std::int64_t work_ns) noexcept {
    const std::lock_guard<std::mutex> lock(mu_);
    if (session_ == nullptr || work_ns <= 0) return;
    const PerfHintApi& api = get_perf_hint_api();
    if (api.available && api.report_actual != nullptr) {
        (void)api.report_actual(static_cast<APerformanceHintSession*>(session_),
                                clamp_duration_ns(work_ns));
    }
}

void PerformanceHintSession::update_target(std::int64_t target_frame_ns) noexcept {
    const std::lock_guard<std::mutex> lock(mu_);
    if (session_ == nullptr || target_frame_ns <= 0) return;
    const PerfHintApi& api = get_perf_hint_api();
    if (api.available && api.update_target != nullptr) {
        target_ns_ = clamp_duration_ns(target_frame_ns);
        (void)api.update_target(static_cast<APerformanceHintSession*>(session_), target_ns_);
    }
}

bool PerformanceHintSession::add_current_thread() {
    const std::lock_guard<std::mutex> lock(mu_);
    const auto tid = static_cast<std::int32_t>(::gettid());
    if (std::find(tids_.begin(), tids_.end(), tid) != tids_.end()) return true;
    tids_.push_back(tid);
    if (apply_threads()) return true;
    tids_.pop_back();
    return false;
}

// Android refuses a list that names a thread that has ended.
void PerformanceHintSession::remove_current_thread() {
    const std::lock_guard<std::mutex> lock(mu_);
    if (std::erase(tids_, static_cast<std::int32_t>(::gettid())) != 0U) (void)apply_threads();
}

bool PerformanceHintSession::apply_threads() {
    const PerfHintApi& api = get_perf_hint_api();
    if (session_ == nullptr || !api.available) return false;
    if (api.set_threads != nullptr &&
        api.set_threads(static_cast<APerformanceHintSession*>(session_), tids_.data(), tids_.size()) == 0) {
        return true;
    }
    APerformanceHintManager* mgr = api.get_manager();
    if (mgr == nullptr) return false;
    APerformanceHintSession* next = api.create_session(mgr, tids_.data(), tids_.size(), target_ns_);
    if (next == nullptr) return false;
    api.close_session(static_cast<APerformanceHintSession*>(session_));
    session_ = next;
    return true;
}

namespace {
bool set_current_thread_nice(int nice) noexcept {
    return ::setpriority(PRIO_PROCESS, static_cast<id_t>(::gettid()), nice) == 0;
}

[[nodiscard]] long read_cpu_number(int cpu, const char* file) noexcept {
    char path[96];
    std::snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/%s", cpu, file);
    long value = 0;
    if (std::FILE* f = std::fopen(path, "re")) {
        if (std::fscanf(f, "%ld", &value) != 1) value = 0;
        std::fclose(f);
    }
    return value;
}

// The cores with at least half the speed of the fastest one; none if that is all of them or just one.
[[nodiscard]] cpu_set_t find_fast_cores() noexcept {
    cpu_set_t fast;
    CPU_ZERO(&fast);
    const int count = static_cast<int>(std::min<long>(::sysconf(_SC_NPROCESSORS_CONF), CPU_SETSIZE));
    for (const char* file : {"cpu_capacity", "cpufreq/cpuinfo_max_freq"}) {
        long best = 0;
        for (int i = 0; i < count; ++i) best = std::max(best, read_cpu_number(i, file));
        if (best == 0) continue;
        for (int i = 0; i < count; ++i) {
            if (read_cpu_number(i, file) * 2 >= best) CPU_SET(i, &fast);
        }
        break;
    }
    if (CPU_COUNT(&fast) < 2 || CPU_COUNT(&fast) == count) CPU_ZERO(&fast);
    return fast;
}
}  // namespace

bool raise_current_thread_priority() noexcept { return set_current_thread_nice(-4); }
bool lower_current_thread_priority() noexcept { return set_current_thread_nice(10); }

bool keep_current_thread_on_fast_cores() noexcept {
    static const cpu_set_t fast = find_fast_cores();
    return CPU_COUNT(&fast) != 0 && ::sched_setaffinity(0, sizeof(fast), &fast) == 0;
}

}  // namespace obs::platform::android_perf

#endif  // __ANDROID__
