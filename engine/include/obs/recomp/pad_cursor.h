// The controller's cursor on the game's maps. The sticks arrive with the screen's frames; the game's thread
// applies them once per frame of its own, with the game's camera and its own search for the tile at a point.

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <optional>
#include <utility>

namespace obs::recomp::shim {

struct PadPoint {
    float x = 0.0f;
    float y = 0.0f;
};

struct PadTile {
    std::int32_t column = 0;
    std::int32_t row = 0;
    [[nodiscard]] bool operator==(const PadTile&) const noexcept = default;
};

// The middle of a tile in the world, and half of its width and height.
struct PadTileShape {
    PadPoint middle{};
    float half_width = 0.0f;
    float half_height = 0.0f;
};

// The game's camera (0x52c180): a point of the screen to one of the world, whose y grows upwards.
struct PadCamera {
    float x = 0.0f;  // of the world, in the middle of the screen
    float y = 0.0f;
    float scale = 1.0f;  // world per pixel
    std::int32_t width = 0;
    std::int32_t height = 0;

    [[nodiscard]] PadPoint to_world(PadPoint p) const noexcept {
        return {(p.x - static_cast<float>(width / 2)) * scale + x,
                (static_cast<float>(height - height / 2) - p.y) * scale + y};
    }
    [[nodiscard]] PadPoint to_screen(PadPoint w) const noexcept {
        return {(w.x - x) / scale + static_cast<float>(width / 2),
                static_cast<float>(height - height / 2) - (w.y - y) / scale};
    }
    [[nodiscard]] bool usable() const noexcept {
        return width > 0 && height > 0 && std::isfinite(x) && std::isfinite(y) && std::isfinite(scale) &&
               scale > 1e-4f && scale < 1e4f;
    }
};

// `tile_at(PadPoint)` returns the tile at a point of the world, or nothing beside the map. The tiles are
// hexagons with a flat top: a line through the middle of one ends at two opposite corners or sides.
template <typename TileAt>
[[nodiscard]] std::optional<PadTileShape> pad_tile_shape(const TileAt& tile_at, PadPoint from) {
    const std::optional<PadTile> tile = tile_at(from);
    if (!tile) return std::nullopt;
    const auto reach = [&](PadPoint p, float dx, float dy) {
        const auto inside = [&](float d) { return tile_at(PadPoint{p.x + dx * d, p.y + dy * d}) == tile; };
        float in = 0.0f;
        float out = 16.0f;
        while (inside(out)) {
            in = out;
            out *= 2.0f;
            if (out > 4096.0f) return -1.0f;
        }
        while (out - in > 0.5f) {
            const float mid = (in + out) * 0.5f;
            (inside(mid) ? in : out) = mid;
        }
        return in;
    };
    PadTileShape shape{from};
    for (const bool across : {true, false, true}) {
        const float ahead = reach(shape.middle, across ? 1.0f : 0.0f, across ? 0.0f : 1.0f);
        const float behind = reach(shape.middle, across ? -1.0f : 0.0f, across ? 0.0f : -1.0f);
        if (ahead < 0.0f || behind < 0.0f) return std::nullopt;
        (across ? shape.middle.x : shape.middle.y) += (ahead - behind) * 0.5f;
        (across ? shape.half_width : shape.half_height) = (ahead + behind) * 0.5f;
    }
    return shape;
}

class PadCursor {
public:
    // The deadzone is round, and the first half of the way is for small steps.
    [[nodiscard]] static PadPoint shape_stick(float x, float y) noexcept {
        constexpr float kDead = 0.16f;
        const float length = std::hypot(x, y);
        if (!(length > kDead)) return {};
        const float pushed = std::min(1.0f, (length - kDead) / (0.96f - kDead));
        const float speed = pushed * (0.35f + 0.65f * pushed);
        return {x / length * speed, y / length * speed};
    }

    // Once per frame of the screen. Sticks from -1 to 1, y down; `snap` in a battle.
    void sticks(float left_x, float left_y, float right_x, float right_y, float seconds, bool snap) {
        const std::lock_guard<std::mutex> lock(mu_);
        left_ = shape_stick(left_x, left_y);
        right_ = shape_stick(right_x, right_y);
        time_ = std::min(time_ + std::clamp(seconds, 0.0f, 0.1f), 0.1f);
        snap_ = snap;
        active_ = true;
    }

    // One tile in a direction, -1 to 1 each, y down.
    void step(int dx, int dy) {
        const std::lock_guard<std::mutex> lock(mu_);
        if (steps_ < 3) {
            step_x_ = std::clamp(dx, -1, 1);
            step_y_ = std::clamp(dy, -1, 1);
            ++steps_;
        }
        active_ = true;
    }

    // Back to the middle of the screen, where the game shows whose turn it is.
    void center() {
        const std::lock_guard<std::mutex> lock(mu_);
        center_ = true;
        active_ = true;
    }

    // A finger, a mouse or a menu has the pointer now.
    void leave() {
        const std::lock_guard<std::mutex> lock(mu_);
        active_ = false;
        steps_ = 0;
        time_ = 0.0f;
        glide_ = {};
        anchor_.reset();
        lane_.reset();
        left_ = right_ = {};
    }

    // Where the cursor is, from 0 to 1 of the screen.
    [[nodiscard]] PadPoint position() const {
        const std::lock_guard<std::mutex> lock(mu_);
        return at_;
    }

    struct Frame {
        bool active = false;
        PadPoint pointer{};  // in the game's pixels
        PadPoint camera{};   // how far the camera moves, in the world
    };

    // Once per frame of the game, on its thread.
    template <typename TileAt>
    [[nodiscard]] Frame frame(PadCamera camera, const TileAt& tile_at) {
        const std::lock_guard<std::mutex> lock(mu_);
        if (!active_ || !camera.usable()) return {};
        const float w = static_cast<float>(camera.width);
        const float h = static_cast<float>(camera.height);
        const float time = std::exchange(time_, 0.0f);
        PadPoint p{at_.x * w, at_.y * h};
        if (std::exchange(center_, false)) {
            p = {w * 0.5f, h * 0.5f};
            anchor_.reset();
            lane_.reset();
            glide_ = {};
            if (snap_) settle(camera, tile_at, p);
        }

        if (anchor_ && steps_ == 0 && glide_.x == 0.0f && glide_.y == 0.0f) {
            // The game showed another place, such as the next man's: the cursor goes there too.
            const PadPoint tile = camera.to_screen(*anchor_);
            if (tile.x < 0.0f || tile.y < 0.0f || tile.x > w || tile.y > h) {
                anchor_.reset();
                lane_.reset();
                rest_ = 0.0f;
                p = {w * 0.5f, h * 0.5f};
            }
        }

        PadPoint pan{right_.x * h * kPanSpeed * time, right_.y * h * kPanSpeed * time};
        const bool pushed = left_.x != 0.0f || left_.y != 0.0f;
        if (pushed) {
            if (anchor_) p = camera.to_screen(*anchor_);
            anchor_.reset();
            lane_.reset();
            glide_ = {};
            rest_ = 0.0f;
            p.x += left_.x * h * kCursorSpeed * time;
            p.y += left_.y * h * kCursorSpeed * time;
            // At the edge the map moves on under the cursor.
            const PadPoint kept{std::clamp(p.x, w * kEdge, w * (1.0f - kEdge)),
                                std::clamp(p.y, h * kEdge, h * (1.0f - kEdge))};
            pan.x += p.x - kept.x;
            pan.y += p.y - kept.y;
            p = kept;
        } else if (snap_ && !anchor_) {
            // Let go: the cursor comes to rest in the middle of its tile.
            rest_ += time;
            if (rest_ >= kSettleAfter) settle(camera, tile_at, p);
        }

        while (steps_ > 0) {
            --steps_;
            take_step(camera, tile_at, p);
        }

        // A tile near the edge comes towards the middle, softly.
        if (glide_.x != 0.0f || glide_.y != 0.0f) {
            const float part = 1.0f - std::exp(-14.0f * time);
            const PadPoint now{glide_.x * part, glide_.y * part};
            glide_ = {glide_.x - now.x, glide_.y - now.y};
            if (std::hypot(glide_.x, glide_.y) < 0.5f) glide_ = {};
            pan.x += now.x;
            pan.y += now.y;
        }

        Frame out{};
        out.active = true;
        out.camera = {pan.x * camera.scale, -pan.y * camera.scale};
        camera.x += out.camera.x;
        camera.y += out.camera.y;
        if (anchor_) {
            const PadPoint tile = camera.to_screen(*anchor_);
            if (right_.x == 0.0f && right_.y == 0.0f) {
                p = tile;
            } else {  // the right stick looks around: the cursor stays on the screen
                anchor_.reset();
                lane_.reset();
                rest_ = 0.0f;
            }
        }
        p = {std::clamp(p.x, 0.0f, w - 1.0f), std::clamp(p.y, 0.0f, h - 1.0f)};
        at_ = {p.x / w, p.y / h};
        out.pointer = p;
        return out;
    }

private:
    static constexpr float kCursorSpeed = 1.15f;  // screen heights per second
    static constexpr float kPanSpeed = 1.5f;
    static constexpr float kEdge = 0.045f;
    static constexpr float kSettleAfter = 0.12f;

    template <typename TileAt>
    void settle(const PadCamera& camera, const TileAt& tile_at, PadPoint p) {
        rest_ = 0.0f;
        const auto shape = pad_tile_shape(tile_at, camera.to_world(p));
        if (shape) anchor_ = shape->middle;
    }

    template <typename TileAt>
    void take_step(const PadCamera& camera, const TileAt& tile_at, PadPoint p) {
        const auto here = pad_tile_shape(tile_at, anchor_ ? *anchor_ : camera.to_world(p));
        if (!here) return;
        PadPoint to = here->middle;
        if (step_x_ == 0) {
            to.y -= static_cast<float>(step_y_) * 2.0f * here->half_height;
            lane_.reset();
        } else {
            // The columns are half a tile apart in height: sideways steps go up and down in turn.
            if (step_y_ != 0) lane_.reset();
            if (!lane_) lane_ = here->middle.y;
            const bool up = step_y_ != 0 ? step_y_ < 0 : here->middle.y < *lane_ + 0.25f * here->half_height;
            to.x += static_cast<float>(step_x_) * 1.5f * here->half_width;
            to.y += up ? here->half_height : -here->half_height;
            if (step_y_ != 0) lane_ = to.y;
        }
        const std::optional<PadTile> tile = tile_at(to);
        const auto next = tile && tile != tile_at(here->middle) ? pad_tile_shape(tile_at, to) : std::nullopt;
        anchor_ = next ? next->middle : here->middle;

        const float w = static_cast<float>(camera.width);
        const float h = static_cast<float>(camera.height);
        const PadPoint on = camera.to_screen(*anchor_);
        glide_ = {on.x - std::clamp(on.x, w * 0.2f, w * 0.8f), on.y - std::clamp(on.y, h * 0.25f, h * 0.65f)};
    }

    mutable std::mutex mu_;
    bool active_ = false;
    bool snap_ = false;
    bool center_ = false;
    PadPoint left_{};
    PadPoint right_{};
    PadPoint at_{0.5f, 0.5f};
    PadPoint glide_{};
    std::optional<PadPoint> anchor_{};  // the middle of the tile that the cursor rests on, in the world
    std::optional<float> lane_{};       // the height at which steps sideways began
    float time_ = 0.0f;
    float rest_ = 0.0f;
    int steps_ = 0;
    int step_x_ = 0;
    int step_y_ = 0;
};

}  // namespace obs::recomp::shim
