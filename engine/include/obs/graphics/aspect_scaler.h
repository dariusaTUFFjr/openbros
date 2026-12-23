// Automatic widescreen / device aspect-ratio scaling for OpenBros.
//
// Battle Brothers adapts its world camera, tactical hex viewport, and Coherent GT HTML/CSS UI
// natively to the reported display/client rectangle (`EnumDisplaySettings`, `GetClientRect`,
// `GetDeviceCaps`). This header computes exact aspect-matched logical dimensions for any phone,
// tablet, ultrawide (20:9 / 21:9), or foldable screen with zero stretching and zero black bars,
// maps default-FBO `glViewport`/`glScissor` rects cleanly to physical surface pixels, and
// unprojects touch/mouse/stylus coordinates back into guest logical pixel coordinates.

#pragma once

#include <algorithm>
#include <cmath>
#include <atomic>
#include <cstdint>

namespace obs::graphics {

struct ViewportRect {
    std::int32_t x = 0;
    std::int32_t y = 0;
    std::int32_t width = 0;
    std::int32_t height = 0;
};

struct DisplayMetrics {
    std::uint32_t physical_width = 1920U;
    std::uint32_t physical_height = 1080U;
    std::uint32_t logical_width = 1920U;
    std::uint32_t logical_height = 1080U;
    float scale_x = 1.0f;
    float scale_y = 1.0f;
    float aspect_ratio = 16.0f / 9.0f;
    float recommended_ui_scale = 1.0f;
};

class AspectScaler {
public:
    // Battle Brothers' UI (`ui/screens.js`) requires at least 720 logical vertical pixels and
    // 1024 logical horizontal pixels to avoid clipping panels, while scaling smoothly to any
    // wider aspect ratio (16:9, 19.5:9, 20:9, 21:9, tablets, foldables).
    static constexpr std::uint32_t kMinLogicalHeight = 720U;
    static constexpr std::uint32_t kMinLogicalWidth = 1024U;
    static constexpr std::uint32_t kDefaultMaxLogicalHeight = 1080U;

    AspectScaler() = default;

    // How many of the game's pixels the screen is high at most. Fewer pixels show a smaller part of the
    // battlefield and the world map, larger. Applies from the next `configure` on.
    static void set_view_height(std::uint32_t pixels) noexcept {
        view_height().store(std::clamp(pixels, kMinLogicalHeight, kDefaultMaxLogicalHeight), std::memory_order_relaxed);
    }
    [[nodiscard]] static std::atomic<std::uint32_t>& view_height() noexcept {
        static std::atomic<std::uint32_t> pixels{kDefaultMaxLogicalHeight};
        return pixels;
    }

    // Recomputes aspect-locked logical dimensions from the physical Android SurfaceView size
    // and optional user render scale (`render_scale` in [0.5, 1.0]).
    DisplayMetrics configure(std::uint32_t phys_w, std::uint32_t phys_h,
                             float render_scale = 1.0f,
                             std::uint32_t max_logical_height = 0U) noexcept {
        if (max_logical_height == 0U) max_logical_height = view_height().load(std::memory_order_relaxed);
        phys_w = std::max<std::uint32_t>(phys_w, 320U);
        phys_h = std::max<std::uint32_t>(phys_h, 240U);
        render_scale = std::clamp(render_scale, 0.5f, 1.0f);

        const double aspect = static_cast<double>(phys_w) / static_cast<double>(phys_h);
        const std::uint32_t target_h = static_cast<std::uint32_t>(
            std::lround(static_cast<double>(phys_h) * static_cast<double>(render_scale)));

        std::uint32_t log_h = std::clamp(target_h, kMinLogicalHeight,
                                         std::max(kMinLogicalHeight, max_logical_height));
        std::uint32_t log_w = static_cast<std::uint32_t>(std::lround(static_cast<double>(log_h) * aspect));
        if (log_w < kMinLogicalWidth) {
            log_w = kMinLogicalWidth;
            log_h = std::max<std::uint32_t>(
                kMinLogicalHeight,
                static_cast<std::uint32_t>(std::lround(static_cast<double>(log_w) / aspect)));
        }
        // Keep even pixel dimensions for clean FBO/MSAA/WebView alignment.
        log_w = (log_w + 1U) & ~1U;
        log_h = (log_h + 1U) & ~1U;

        metrics_.physical_width = phys_w;
        metrics_.physical_height = phys_h;
        metrics_.logical_width = log_w;
        metrics_.logical_height = log_h;
        metrics_.scale_x = static_cast<float>(phys_w) / static_cast<float>(log_w);
        metrics_.scale_y = static_cast<float>(phys_h) / static_cast<float>(log_h);
        metrics_.aspect_ratio = static_cast<float>(aspect);

        // Recommend a comfortable mobile `setUIScale` based on logical height (1.0 at 1080p,
        // slightly larger on high-DPI widescreen phones where Battle Brothers' 720p UI shines).
        const float base_ui = std::clamp(static_cast<float>(log_h) / 900.0f, 1.0f, 1.5f);
        metrics_.recommended_ui_scale = std::round(base_ui * 20.0f) / 20.0f;
        return metrics_;
    }

    // Another screen size for a game that keeps its own: only the scale changes.
    DisplayMetrics fit_screen(std::uint32_t phys_w, std::uint32_t phys_h) noexcept {
        metrics_.physical_width = std::max<std::uint32_t>(phys_w, 320U);
        metrics_.physical_height = std::max<std::uint32_t>(phys_h, 240U);
        metrics_.scale_x = static_cast<float>(metrics_.physical_width) / static_cast<float>(metrics_.logical_width);
        metrics_.scale_y = static_cast<float>(metrics_.physical_height) / static_cast<float>(metrics_.logical_height);
        return metrics_;
    }

    [[nodiscard]] const DisplayMetrics& metrics() const noexcept { return metrics_; }

    // Maps a guest logical viewport/scissor rect on the default framebuffer (`FBO 0`) to
    // physical surface pixels. Offscreen FBOs (`!= 0`) must NOT be scaled.
    [[nodiscard]] ViewportRect map_default_fbo_rect(std::int32_t x, std::int32_t y,
                                                    std::int32_t w, std::int32_t h) const noexcept {
        return {
            static_cast<std::int32_t>(std::lround(static_cast<float>(x) * metrics_.scale_x)),
            static_cast<std::int32_t>(std::lround(static_cast<float>(y) * metrics_.scale_y)),
            std::max<std::int32_t>(1, static_cast<std::int32_t>(std::lround(static_cast<float>(w) * metrics_.scale_x))),
            std::max<std::int32_t>(1, static_cast<std::int32_t>(std::lround(static_cast<float>(h) * metrics_.scale_y))),
        };
    }

    // Converts a physical screen touch/pointer coordinate `(px, py)` into guest logical client
    // pixel coordinates `(gx, gy)` matching `GetClientRect` and `WM_MOUSEMOVE` / `WM_LBUTTONDOWN`.
    void physical_to_guest(float px, float py, float& gx, float& gy) const noexcept {
        gx = std::clamp(px / metrics_.scale_x, 0.0f, static_cast<float>(metrics_.logical_width));
        gy = std::clamp(py / metrics_.scale_y, 0.0f, static_cast<float>(metrics_.logical_height));
    }

    // Inverse mapping for overlay/WebView cursor positioning.
    void guest_to_physical(float gx, float gy, float& px, float& py) const noexcept {
        px = gx * metrics_.scale_x;
        py = gy * metrics_.scale_y;
    }

private:
    DisplayMetrics metrics_{};
};

}  // namespace obs::graphics
