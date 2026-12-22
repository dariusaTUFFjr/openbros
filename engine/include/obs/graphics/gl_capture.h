// Lightweight OpenGL 3.3 -> GLES 3.2 Call Capture Ring Buffer (`obs::graphics`).
//
// Battle Brothers counterpart to OpenWSE2's D3D9 draw capture: captures per-frame GL draw calls,
// shader binds, texture uploads, FBO binds, and viewport rects into a bounded ring buffer for
// offline graphics debugging and regression tests.

#pragma once

#include <cstdint>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

namespace obs::graphics {

enum class GlCaptureKind : std::uint8_t {
    frame_begin = 0,
    use_program,
    bind_fbo,
    viewport,
    tex_image_2d,
    draw_arrays,
    draw_elements,
    swap_buffers,
};

struct GlCaptureEvent {
    std::uint64_t frame = 0U;
    GlCaptureKind kind = GlCaptureKind::frame_begin;
    std::uint32_t a = 0U;
    std::uint32_t b = 0U;
    std::uint32_t c = 0U;
    std::uint32_t d = 0U;
};

class GlCallCapture {
public:
    explicit GlCallCapture(std::size_t capacity = 4096U) : capacity_(capacity) {}

    void set_enabled(bool enabled) noexcept {
        std::lock_guard<std::mutex> lock(mu_);
        enabled_ = enabled;
    }

    [[nodiscard]] bool enabled() const noexcept {
        std::lock_guard<std::mutex> lock(mu_);
        return enabled_;
    }

    void record(GlCaptureKind kind,
                std::uint32_t a = 0U,
                std::uint32_t b = 0U,
                std::uint32_t c = 0U,
                std::uint32_t d = 0U) {
        std::lock_guard<std::mutex> lock(mu_);
        if (!enabled_) return;
        if (kind == GlCaptureKind::frame_begin) ++frame_;
        if (events_.size() >= capacity_) {
            events_.erase(events_.begin());
        }
        events_.push_back(GlCaptureEvent{frame_, kind, a, b, c, d});
    }

    void clear() {
        std::lock_guard<std::mutex> lock(mu_);
        events_.clear();
        frame_ = 0U;
    }

    [[nodiscard]] std::vector<GlCaptureEvent> snapshot() const {
        std::lock_guard<std::mutex> lock(mu_);
        return events_;
    }

    [[nodiscard]] std::string to_json() const {
        static constexpr const char* kNames[] = {
            "frame_begin", "use_program", "bind_fbo", "viewport",
            "tex_image_2d", "draw_arrays", "draw_elements", "swap_buffers",
        };
        std::lock_guard<std::mutex> lock(mu_);
        std::ostringstream oss;
        oss << "{\"frames\":" << frame_ << ",\"events\":[";
        for (std::size_t i = 0; i < events_.size(); ++i) {
            if (i != 0U) oss << ',';
            const auto& e = events_[i];
            const auto idx = static_cast<std::size_t>(e.kind);
            oss << "{\"f\":" << e.frame << ",\"op\":\"" << (idx < 8U ? kNames[idx] : "unknown")
                << "\",\"a\":" << e.a << ",\"b\":" << e.b
                << ",\"c\":" << e.c << ",\"d\":" << e.d << '}';
        }
        oss << "]}";
        return oss.str();
    }

private:
    mutable std::mutex mu_;
    std::size_t capacity_ = 4096U;
    bool enabled_ = false;
    std::uint64_t frame_ = 0U;
    std::vector<GlCaptureEvent> events_;
};

}  // namespace obs::graphics
