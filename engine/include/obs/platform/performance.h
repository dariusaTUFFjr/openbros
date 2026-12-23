// Platform seam: thermal throttling awareness, display frame-rate caps (30/60/90/120 Hz +
// uncapped), deterministic clock-driven frame pacing, and persistent performance settings
// (ported from OpenWSE2 `wse/platform/performance.h` for OpenBros).

#pragma once

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <sstream>
#include <string>
#include <string_view>

#include "obs/platform/vfs.h"

namespace obs::platform {

enum class FrameRateCap : std::uint8_t {
    Uncapped = 0,
    Fps30 = 30,
    Fps60 = 60,
    Fps90 = 90,
    Fps120 = 120,
    Fps144 = 144,
    Fps165 = 165,
};

[[nodiscard]] constexpr std::int32_t frame_rate_cap_hz(FrameRateCap cap) noexcept {
    switch (cap) {
        case FrameRateCap::Uncapped: return 0;
        case FrameRateCap::Fps30: return 30;
        case FrameRateCap::Fps60: return 60;
        case FrameRateCap::Fps90: return 90;
        case FrameRateCap::Fps120: return 120;
        case FrameRateCap::Fps144: return 144;
        case FrameRateCap::Fps165: return 165;
    }
    return 60;
}

[[nodiscard]] constexpr FrameRateCap frame_rate_cap_from_hz(std::int32_t hz) noexcept {
    if (hz <= 0) return FrameRateCap::Uncapped;
    if (hz <= 30) return FrameRateCap::Fps30;
    if (hz <= 60) return FrameRateCap::Fps60;
    if (hz <= 90) return FrameRateCap::Fps90;
    if (hz <= 120) return FrameRateCap::Fps120;
    if (hz <= 144) return FrameRateCap::Fps144;
    return FrameRateCap::Fps165;
}

// Matches Android `PowerManager.THERMAL_STATUS_*` (0..6).
enum class ThermalStatus : std::uint8_t {
    None = 0,
    Light = 1,
    Moderate = 2,
    Severe = 3,
    Critical = 4,
    Emergency = 5,
    Shutdown = 6,
};

enum class ThermalTier : std::uint8_t {
    Nominal = 0,
    Elevated = 1,
    Throttled = 2,
    Critical = 3,
};

[[nodiscard]] constexpr ThermalStatus sanitize_thermal_status(std::int32_t raw) noexcept {
    if (raw <= 0) return ThermalStatus::None;
    if (raw >= static_cast<std::int32_t>(ThermalStatus::Shutdown)) return ThermalStatus::Shutdown;
    return static_cast<ThermalStatus>(raw);
}

[[nodiscard]] constexpr std::string_view thermal_tier_name(ThermalTier tier) noexcept {
    switch (tier) {
        case ThermalTier::Nominal: return "nominal";
        case ThermalTier::Elevated: return "elevated";
        case ThermalTier::Throttled: return "throttled";
        case ThermalTier::Critical: return "critical";
    }
    return "nominal";
}

struct ThermalSnapshot {
    ThermalStatus status = ThermalStatus::None;
    float headroom = 0.0f;
    bool headroom_valid = false;

    [[nodiscard]] static ThermalSnapshot make(std::int32_t raw_status, float raw_headroom) noexcept {
        ThermalSnapshot snap{};
        snap.status = sanitize_thermal_status(raw_status);
        if (std::isfinite(raw_headroom) && raw_headroom >= 0.0f) {
            snap.headroom = std::clamp(raw_headroom, 0.0f, 4.0f);
            snap.headroom_valid = true;
        }
        return snap;
    }

    [[nodiscard]] ThermalTier evaluate_tier() const noexcept {
        if (status >= ThermalStatus::Critical || (headroom_valid && headroom >= 1.15f)) {
            return ThermalTier::Critical;
        }
        if (status == ThermalStatus::Severe || (headroom_valid && headroom >= 0.95f)) {
            return ThermalTier::Throttled;
        }
        if (status == ThermalStatus::Moderate || (headroom_valid && headroom >= 0.75f)) {
            return ThermalTier::Elevated;
        }
        return ThermalTier::Nominal;
    }
};

struct PerformanceSettings {
    std::int32_t version = 1;
    FrameRateCap frame_rate_cap = FrameRateCap::Fps60;
    bool thermal_throttling_enabled = true;
    bool cas_sharpening_enabled = false;
    float cas_sharpness = 0.35f;
    float ui_scale = 1.25f;

    [[nodiscard]] bool operator==(const PerformanceSettings&) const noexcept = default;
};

inline void sanitize_performance_settings(PerformanceSettings& s) noexcept {
    s.version = 1;
    s.frame_rate_cap = frame_rate_cap_from_hz(frame_rate_cap_hz(s.frame_rate_cap));
    s.cas_sharpness = std::isfinite(s.cas_sharpness) ? std::clamp(s.cas_sharpness, 0.0f, 1.0f) : 0.35f;
    s.ui_scale = std::isfinite(s.ui_scale) ? std::clamp(s.ui_scale, 0.75f, 2.0f) : 1.25f;
}

// Deterministic frame-pacing controller with thermal headroom step-down.
class FramePacer {
public:
    explicit FramePacer(PerformanceSettings settings = {}) : settings_(settings) {
        sanitize_performance_settings(settings_);
    }

    void set_settings(PerformanceSettings settings) noexcept {
        sanitize_performance_settings(settings);
        settings_ = settings;
    }

    void update_thermal(ThermalSnapshot snap) noexcept {
        thermal_ = snap;
        tier_ = settings_.thermal_throttling_enabled ? snap.evaluate_tier() : ThermalTier::Nominal;
    }

    [[nodiscard]] ThermalTier thermal_tier() const noexcept { return tier_; }

    // Effective cap honors both user choice and thermal tier (steps down to 60 at Throttled,
    // 30 at Critical so the phone never hits hard OS shutdown).
    [[nodiscard]] FrameRateCap effective_cap() const noexcept {
        FrameRateCap cap = settings_.frame_rate_cap;
        if (!settings_.thermal_throttling_enabled) return cap;
        const std::int32_t hz = frame_rate_cap_hz(cap);
        if (tier_ == ThermalTier::Critical) {
            return FrameRateCap::Fps30;
        }
        if (tier_ == ThermalTier::Throttled && (hz == 0 || hz > 60)) {
            return FrameRateCap::Fps60;
        }
        return cap;
    }

    [[nodiscard]] std::int64_t target_frame_ns() const noexcept {
        const std::int32_t hz = frame_rate_cap_hz(effective_cap());
        if (hz <= 0) return 0;
        return 1000000000LL / static_cast<std::int64_t>(hz);
    }

    // Returns how many nanoseconds to sleep before presenting the next frame.
    [[nodiscard]] std::int64_t compute_sleep_ns(std::int64_t now_ns) noexcept {
        const std::int64_t interval = target_frame_ns();
        if (interval <= 0) {
            next_deadline_ns_ = now_ns;
            return 0;
        }
        if (next_deadline_ns_ == 0 || now_ns - next_deadline_ns_ > interval * 3) {
            next_deadline_ns_ = now_ns + interval;
            return 0;
        }
        const std::int64_t wait_ns = next_deadline_ns_ - now_ns;
        next_deadline_ns_ += interval;
        return wait_ns > 0 ? wait_ns : 0;
    }

    [[nodiscard]] std::string to_json() const {
        std::ostringstream oss;
        oss << "{\"version\":" << settings_.version
            << ",\"fps_cap\":" << frame_rate_cap_hz(settings_.frame_rate_cap)
            << ",\"effective_fps\":" << frame_rate_cap_hz(effective_cap())
            << ",\"thermal_tier\":\"" << thermal_tier_name(tier_)
            << "\",\"thermal_throttling\":" << (settings_.thermal_throttling_enabled ? "true" : "false")
            << ",\"cas_enabled\":" << (settings_.cas_sharpening_enabled ? "true" : "false")
            << ",\"cas_sharpness\":" << settings_.cas_sharpness
            << ",\"ui_scale\":" << settings_.ui_scale << '}';
        return oss.str();
    }

private:
    PerformanceSettings settings_{};
    ThermalSnapshot thermal_{};
    ThermalTier tier_ = ThermalTier::Nominal;
    std::int64_t next_deadline_ns_ = 0;
};

}  // namespace obs::platform
