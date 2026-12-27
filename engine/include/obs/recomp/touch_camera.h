// Fingers on the game's maps, as on any map of a phone: the place that a finger took hold of stays under it at
// every size of the map, two fingers change the size around the place between them, and a map that was let go
// in motion glides to a stop. The game's own drag moves its camera by the way of a mouse, and its wheel knows
// whole steps only. The game's thread asks once per frame where the camera belongs.

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>
#include <optional>

#include "obs/recomp/pad_cursor.h"

namespace obs::recomp::shim {

class TouchCamera {
public:
    // One finger, or the middle of two and their distance. Again whenever a finger lands or leaves.
    void hold(PadPoint at, float distance, std::uint64_t now_ms) {
        if (last_ && (held_ || owed_)) {
            // The way since the last frame, which the new hold would forget.
            const PadPoint place = anchored_ ? place_ : last_->to_world(grip_);
            const PadPoint under = last_->to_world(finger_);
            last_->x += place.x - under.x;
            last_->y += place.y - under.y;
        }
        held_ = true;
        owed_ = false;
        anchored_ = false;
        speed_ = {};
        grip_ = finger_ = at;
        grip_distance_ = distance_ = distance;
        way_.assign(1U, Step{now_ms, at});
    }

    void move(PadPoint at, float distance, std::uint64_t now_ms) {
        if (!held_) return;
        finger_ = at;
        distance_ = distance;
        way_.push_back({now_ms, at});
        while (way_.size() > 2U && way_.front().ms + kSpeedMs < now_ms) way_.pop_front();
    }

    // The last finger left. The map glides on if the finger was still moving, unless it `rests`.
    void release(std::uint64_t now_ms, bool rests = false) {
        if (!held_) return;
        held_ = false;
        owed_ = true;  // the next frame still moves the map to where the finger left
        speed_ = {};
        if (rests) return;
        const Step& first = way_.front();
        const Step& last = way_.back();
        if (way_.size() < 3U || last.ms + kRestMs < now_ms || last.ms < first.ms + kLeastMs) return;
        const float per_second = 1000.0f / static_cast<float>(last.ms - first.ms);
        speed_ = {(last.at.x - first.at.x) * per_second, (last.at.y - first.at.y) * per_second};
        const float fast = std::hypot(speed_.x, speed_.y);
        if (fast < kLeastSpeed) speed_ = {};
        else if (fast > kMostSpeed) speed_ = {speed_.x * kMostSpeed / fast, speed_.y * kMostSpeed / fast};
    }

    // Returns whether the map was still visibly gliding: then a finger only stops it.
    bool stop() noexcept {
        const bool glided = std::hypot(speed_.x, speed_.y) >= kSeenSpeed;
        held_ = false;
        speed_ = {};
        return glided;
    }

    [[nodiscard]] bool held() const noexcept { return held_; }
    [[nodiscard]] bool gliding() const noexcept { return speed_.x != 0.0f || speed_.y != 0.0f; }

    // The camera of this frame, or nothing if it is the game's own. `game_drags`: the game still takes mouse
    // messages of a drag, which move its camera a second time.
    [[nodiscard]] std::optional<PadCamera> frame(const PadCamera& game, float least, float most, float seconds,
                                                 bool game_drags) {
        if (!game.usable()) {
            forget();
            return std::nullopt;
        }
        const PadCamera before = last_.value_or(game);
        const bool holds = held_ || owed_;
        if (!holds && !game_drags) {
            // Someone else moves the camera, such as a script: a glide does not argue.
            const float other = std::max(std::fabs(game.x - before.x), std::fabs(game.y - before.y));
            if (gliding() && other > 0.5f * game.scale) speed_ = {};
        }
        PadCamera next = game;
        const auto glide = [&] {
            const float time = std::clamp(seconds, 0.0f, 0.05f);
            const float left = std::exp(-kBrake * time);
            const float way = (1.0f - left) / kBrake;  // the whole way in this time while it brakes
            next.x = before.x - speed_.x * way * next.scale;
            next.y = before.y + speed_.y * way * next.scale;
            speed_ = {speed_.x * left, speed_.y * left};
            if (std::hypot(speed_.x, speed_.y) < kStopSpeed) speed_ = {};
        };
        if (holds) {
            owed_ = false;
            if (!anchored_) {
                anchored_ = true;
                place_ = with_size_of(before, game).to_world(grip_);
                grip_scale_ = before.scale;
            }
            if (grip_distance_ > 0.0f && distance_ > 0.0f && least > 0.0f && least <= most) {
                next.scale = std::clamp(grip_scale_ * grip_distance_ / distance_, least, most);
                // At the smallest or largest size the fingers turn around without a dead way.
                grip_scale_ = next.scale;
                grip_distance_ = distance_;
            }
            const PadPoint under = next.to_world(finger_);
            next.x += place_.x - under.x;
            next.y += place_.y - under.y;
            // Nothing was owed: the glide begins at once.
            if (gliding() && std::hypot(next.x - before.x, next.y - before.y) < next.scale) glide();
        } else if (gliding() || (game_drags && last_)) {
            glide();
        } else {
            last_ = game;
            return std::nullopt;
        }
        wanted_ = next;
        return next;
    }

    // What the game made of it: it keeps its camera on the map.
    void done(const PadCamera& is) {
        last_ = is;
        const float near = 0.01f * is.scale;
        const bool edge_x = std::fabs(is.x - wanted_.x) > near + std::fabs(is.x) * 1e-5f;
        const bool edge_y = std::fabs(is.y - wanted_.y) > near + std::fabs(is.y) * 1e-5f;
        if (edge_x) speed_.x = 0.0f;
        if (edge_y) speed_.y = 0.0f;
        if (held_ && (edge_x || edge_y)) place_ = is.to_world(finger_);  // back at once when the finger turns
    }

    // Another scene, whose camera has nothing to do with the last one.
    void forget() noexcept {
        (void)stop();
        owed_ = false;
        last_.reset();
    }

private:
    struct Step {
        std::uint64_t ms = 0U;
        PadPoint at{};
    };

    static constexpr std::uint64_t kSpeedMs = 90U;  // the end of a drag that says how fast it was
    static constexpr std::uint64_t kLeastMs = 12U;
    static constexpr std::uint64_t kRestMs = 50U;    // a finger that rested before it left
    static constexpr float kLeastSpeed = 120.0f;     // pixels per second
    static constexpr float kMostSpeed = 6000.0f;
    static constexpr float kStopSpeed = 12.0f;
    static constexpr float kSeenSpeed = 60.0f;
    static constexpr float kBrake = 3.4f;            // per second

    static PadCamera with_size_of(PadCamera c, const PadCamera& size) noexcept {
        c.width = size.width;
        c.height = size.height;
        return c;
    }

    bool held_ = false;
    bool owed_ = false;   // the fingers left, but no frame has drawn their last way yet
    bool anchored_ = false;
    PadPoint grip_{};     // where the fingers took hold
    PadPoint finger_{};   // where they are
    PadPoint place_{};    // of the world, under them
    PadPoint speed_{};    // of the glide, in pixels per second
    float grip_distance_ = 0.0f;
    float distance_ = 0.0f;
    float grip_scale_ = 1.0f;
    PadCamera wanted_{};
    std::optional<PadCamera> last_;  // after the last frame
    std::deque<Step> way_;
};

}  // namespace obs::recomp::shim
