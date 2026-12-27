// Unified Thread-Safe Win32 Input Hub, Battle Brothers Hex Touch Gesture Engine & Issue #16
// Unicode Custom Label Codec for OpenBros (M5, adapted from OpenWSE2).
//
// Bridges Android touch gestures, native USB/Bluetooth keyboard+mouse (`NativeKeyboardMapper`,
// a captured mouse), and gamepads (`GamepadBindings`) into Win32 `USER32` messages
// (`PeekMessageW`, `GetAsyncKeyState`, `GetCursorPos`) in logical guest pixel coordinates.

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "obs/recomp/pad_cursor.h"
#include "obs/recomp/touch_camera.h"

namespace obs::recomp::shim {

// Standard Win32 message IDs consumed by Battle Brothers' SFML/Win32 window loop.
namespace wm {
inline constexpr std::uint32_t kKeyDown = 0x0100U;
inline constexpr std::uint32_t kKeyUp = 0x0101U;
inline constexpr std::uint32_t kChar = 0x0102U;
inline constexpr std::uint32_t kMouseMove = 0x0200U;
inline constexpr std::uint32_t kLButtonDown = 0x0201U;
inline constexpr std::uint32_t kLButtonUp = 0x0202U;
inline constexpr std::uint32_t kRButtonDown = 0x0204U;
inline constexpr std::uint32_t kRButtonUp = 0x0205U;
inline constexpr std::uint32_t kMButtonDown = 0x0207U;
inline constexpr std::uint32_t kMButtonUp = 0x0208U;
inline constexpr std::uint32_t kMouseWheel = 0x020AU;
}  // namespace wm

struct Win32Msg {
    std::uint32_t hwnd = 0x00010001U;
    std::uint32_t message = 0U;
    std::uint32_t wparam = 0U;
    std::uint32_t lparam = 0U;
    std::uint32_t time_ms = 0U;
    std::int32_t pt_x = 0;
    std::int32_t pt_y = 0;
    bool over_page = false;  // the pointer is on a menu, or gone, and not on the game's world
    std::uint8_t after_frames = 0U;  // frames that must end between the message before and this one
    bool map_drag = false;  // part of moving the map: the game gets it, but marks no tile under the finger
    bool pad_move = false;  // of the controller's cursor
    bool tap = false;       // of a finger, which has no pointer: the game marks no tile for it
};

struct HexGestureConfig {
    std::uint32_t hover_hold_ms = 250U;     // 150..700 ms press-and-hold hover tooltip delay
    float drag_threshold_px = 10.0f;        // Finger travel that makes a tap a drag; the app sets it from the screen's density
    std::uint32_t drag_delay_ms = 60U;      // Time for a second finger to land: a pinch must not start as a drag
    float pinch_step = 1.25f;               // Finger distance ratio per wheel step: the game's own zoom per step
};

// Issue #16 (OpenWSE2): UTF-8 <-> `\uXXXX` JSON string escaping so Cyrillic, CJK, and Arabic
// custom hotkey labels round-trip cleanly between Kotlin Android overlays and C++ JSON configs.
[[nodiscard]] inline std::string encode_json_unicode(std::string_view utf8) {
    std::string out;
    out.reserve(utf8.size() + 8U);
    for (std::size_t i = 0; i < utf8.size();) {
        const unsigned char b0 = static_cast<unsigned char>(utf8[i]);
        if (b0 < 0x80U) {
            switch (b0) {
                case '"':  out += "\\\""; break;
                case '\\': out += "\\\\"; break;
                case '\n': out += "\\n"; break;
                case '\r': out += "\\r"; break;
                case '\t': out += "\\t"; break;
                default:
                    if (b0 < 0x20U) {
                        char buf[8];
                        std::snprintf(buf, sizeof(buf), "\\u%04X", b0);
                        out += buf;
                    } else {
                        out.push_back(static_cast<char>(b0));
                    }
                    break;
            }
            ++i;
            continue;
        }
        std::uint32_t cp = 0U;
        std::size_t len = 1U;
        if ((b0 & 0xE0U) == 0xC0U && i + 1U < utf8.size()) {
            cp = ((b0 & 0x1FU) << 6U) | (static_cast<unsigned char>(utf8[i + 1U]) & 0x3FU);
            len = 2U;
        } else if ((b0 & 0xF0U) == 0xE0U && i + 2U < utf8.size()) {
            cp = ((b0 & 0x0FU) << 12U) |
                 ((static_cast<unsigned char>(utf8[i + 1U]) & 0x3FU) << 6U) |
                 (static_cast<unsigned char>(utf8[i + 2U]) & 0x3FU);
            len = 3U;
        } else if ((b0 & 0xF8U) == 0xF0U && i + 3U < utf8.size()) {
            cp = ((b0 & 0x07U) << 18U) |
                 ((static_cast<unsigned char>(utf8[i + 1U]) & 0x3FU) << 12U) |
                 ((static_cast<unsigned char>(utf8[i + 2U]) & 0x3FU) << 6U) |
                 (static_cast<unsigned char>(utf8[i + 3U]) & 0x3FU);
            len = 4U;
        } else {
            ++i;
            continue;
        }
        i += len;
        if (cp <= 0xFFFFU) {
            char buf[8];
            std::snprintf(buf, sizeof(buf), "\\u%04X", cp);
            out += buf;
        } else {
            const std::uint32_t v = cp - 0x10000U;
            char buf[16];
            std::snprintf(buf, sizeof(buf), "\\u%04X\\u%04X",
                          0xD800U + (v >> 10U), 0xDC00U + (v & 0x3FFU));
            out += buf;
        }
    }
    return out;
}

[[nodiscard]] inline std::string decode_json_unicode(std::string_view esc) {
    auto hex_val = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
        if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
        return -1;
    };
    auto append_utf8 = [](std::string& out, std::uint32_t cp) {
        if (cp < 0x80U) {
            out.push_back(static_cast<char>(cp));
        } else if (cp < 0x800U) {
            out.push_back(static_cast<char>(0xC0U | (cp >> 6U)));
            out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
        } else if (cp < 0x10000U) {
            out.push_back(static_cast<char>(0xE0U | (cp >> 12U)));
            out.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
            out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
        } else {
            out.push_back(static_cast<char>(0xF0U | (cp >> 18U)));
            out.push_back(static_cast<char>(0x80U | ((cp >> 12U) & 0x3FU)));
            out.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
            out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
        }
    };
    std::string out;
    out.reserve(esc.size());
    for (std::size_t i = 0; i < esc.size(); ++i) {
        if (esc[i] != '\\' || i + 1U >= esc.size()) {
            out.push_back(esc[i]);
            continue;
        }
        const char n = esc[++i];
        if (n == 'u' && i + 4U < esc.size()) {
            int h0 = hex_val(esc[i + 1U]), h1 = hex_val(esc[i + 2U]),
                h2 = hex_val(esc[i + 3U]), h3 = hex_val(esc[i + 4U]);
            if (h0 >= 0 && h1 >= 0 && h2 >= 0 && h3 >= 0) {
                std::uint32_t cp = static_cast<std::uint32_t>((h0 << 12) | (h1 << 8) | (h2 << 4) | h3);
                i += 4U;
                // Decode UTF-16 surrogate pair if present.
                if (cp >= 0xD800U && cp <= 0xDBFFU && i + 6U < esc.size() &&
                    esc[i + 1U] == '\\' && esc[i + 2U] == 'u') {
                    int l0 = hex_val(esc[i + 3U]), l1 = hex_val(esc[i + 4U]),
                        l2 = hex_val(esc[i + 5U]), l3 = hex_val(esc[i + 6U]);
                    if (l0 >= 0 && l1 >= 0 && l2 >= 0 && l3 >= 0) {
                        const std::uint32_t lo = static_cast<std::uint32_t>((l0 << 12) | (l1 << 8) | (l2 << 4) | l3);
                        if (lo >= 0xDC00U && lo <= 0xDFFFU) {
                            cp = 0x10000U + (((cp - 0xD800U) << 10U) | (lo - 0xDC00U));
                            i += 6U;
                        }
                    }
                }
                append_utf8(out, cp);
                continue;
            }
        }
        switch (n) {
            case 'n': out.push_back('\n'); break;
            case 'r': out.push_back('\r'); break;
            case 't': out.push_back('\t'); break;
            default: out.push_back(n); break;
        }
    }
    return out;
}

class InputHub {
public:
    // Matches OpenWSE2 `NativeKeyboardMapper.aspectButtonScale`: keeps 20:9 phones at 1.0 and
    // scales touch buttons cleanly on 16:9, 16:10, and 4:3 tablets.
    [[nodiscard]] static float aspect_button_scale(float width_px, float height_px) noexcept {
        if (width_px <= 1.0f || height_px <= 1.0f) return 1.0f;
        return std::clamp((width_px / height_px) / 1.85f, 0.70f, 1.0f);
    }

    static constexpr std::uint32_t pack_xy(std::int32_t x, std::int32_t y) noexcept {
        return (static_cast<std::uint32_t>(static_cast<std::uint16_t>(x)) & 0xFFFFU) |
               ((static_cast<std::uint32_t>(static_cast<std::uint16_t>(y)) & 0xFFFFU) << 16U);
    }

    void set_hex_config(HexGestureConfig cfg) noexcept {
        std::lock_guard<std::mutex> lock(mu_);
        cfg.hover_hold_ms = std::clamp<std::uint32_t>(cfg.hover_hold_ms, 150U, 700U);
        hex_cfg_ = cfg;
    }

    [[nodiscard]] HexGestureConfig hex_config() const noexcept {
        std::lock_guard<std::mutex> lock(mu_);
        return hex_cfg_;
    }

    // In game pixels: how far a finger may slip on this screen and still tap.
    void set_drag_threshold(float px) noexcept {
        std::lock_guard<std::mutex> lock(mu_);
        if (px > 0.0f) hex_cfg_.drag_threshold_px = std::clamp(px, 4.0f, 80.0f);
    }

    // --- Direct Keyboard & Mouse injection (used by NativeKeyboardMapper / mouse / gamepad) ---
    void push_key(std::uint32_t vk, bool down, std::uint32_t time_ms = 0U) {
        std::lock_guard<std::mutex> lock(mu_);
        if (vk < vk_down_.size()) vk_down_[vk] = down;
        queue_.push_back({hwnd_, down ? wm::kKeyDown : wm::kKeyUp, vk, down ? 1U : 0xC0000001U, time_ms, cursor_x_, cursor_y_});
    }

    void push_char(std::uint32_t codepoint, std::uint32_t time_ms = 0U) {
        std::lock_guard<std::mutex> lock(mu_);
        auto unit = [&](std::uint32_t u) { queue_.push_back({hwnd_, wm::kChar, u, 1U, time_ms, cursor_x_, cursor_y_}); };
        if (codepoint > 0xFFFFU) {  // WM_CHAR carries UTF-16 code units
            unit(0xD800U + ((codepoint - 0x10000U) >> 10U));
            unit(0xDC00U + ((codepoint - 0x10000U) & 0x3FFU));
        } else {
            unit(codepoint);
        }
    }

    void push_mouse_move(std::int32_t x, std::int32_t y, std::uint32_t time_ms = 0U) {
        std::lock_guard<std::mutex> lock(mu_);
        cursor_x_ = x;
        cursor_y_ = y;
        queue_.push_back({hwnd_, wm::kMouseMove, current_mouse_wparam_locked(), pack_xy(x, y), time_ms, x, y});
    }

    // The pointer is on a menu, or the finger is gone: the game takes its marker and tooltip off the map.
    void push_pointer_off_world(std::int32_t x, std::int32_t y, std::uint32_t time_ms = 0U) {
        std::lock_guard<std::mutex> lock(mu_);
        cursor_x_ = x;
        cursor_y_ = y;
        push_off_world_locked(time_ms);
    }

    void push_mouse_button(int button /*0=L, 1=R, 2=M*/, bool down, std::int32_t x, std::int32_t y,
                           std::uint32_t time_ms = 0U) {
        std::lock_guard<std::mutex> lock(mu_);
        cursor_x_ = x;
        cursor_y_ = y;
        std::uint32_t msg = wm::kLButtonDown;
        if (button == 0) {
            vk_down_[0x01] = down;
            msg = down ? wm::kLButtonDown : wm::kLButtonUp;
        } else if (button == 1) {
            vk_down_[0x02] = down;
            msg = down ? wm::kRButtonDown : wm::kRButtonUp;
        } else {
            vk_down_[0x04] = down;
            msg = down ? wm::kMButtonDown : wm::kMButtonUp;
        }
        queue_.push_back({hwnd_, msg, current_mouse_wparam_locked(), pack_xy(x, y), time_ms, x, y});
    }

    // A controller's button at its cursor. The game finds the tile in one frame and is clicked in the next.
    void push_pad_click(int button, std::uint32_t time_ms = 0U) {
        std::lock_guard<std::mutex> lock(mu_);
        emit_tap_locked(button, cursor_x_, cursor_y_, time_ms, false);
    }

    // Moves the pointer to the controller's cursor, if it is somewhere else.
    void push_pad_move(std::int32_t x, std::int32_t y) {
        std::lock_guard<std::mutex> lock(mu_);
        if (x == cursor_x_ && y == cursor_y_ && !over_page_) return;
        cursor_x_ = x;
        cursor_y_ = y;
        if (!queue_.empty() && queue_.back().pad_move) queue_.pop_back();  // the game did not take it yet
        queue_.push_back({hwnd_, wm::kMouseMove, current_mouse_wparam_locked(), pack_xy(x, y), 0U, x, y});
        queue_.back().pad_move = true;
    }

    PadCursor pad;

    void push_mouse_wheel(std::int32_t wheel_delta, std::int32_t x, std::int32_t y, std::uint32_t time_ms = 0U) {
        std::lock_guard<std::mutex> lock(mu_);
        cursor_x_ = x;
        cursor_y_ = y;
        const std::uint32_t wp = (static_cast<std::uint32_t>(static_cast<std::int16_t>(wheel_delta)) << 16U) |
                                 current_mouse_wparam_locked();
        queue_.push_back({hwnd_, wm::kMouseWheel, wp, pack_xy(x, y), time_ms, x, y});
    }

    // --- Battle Brothers Hex Touch Gesture State Machine ---
    void on_touch_down(int pointer_id, float gx, float gy, std::uint64_t now_ms) {
        std::lock_guard<std::mutex> lock(mu_);
        if (active_pointers_ == 0) {
            p0_id_ = pointer_id;
            p0_start_x_ = p0_x_ = gx;
            p0_start_y_ = p0_y_ = gy;
            p0_down_ms_ = now_ms;
            rest_x_ = gx;
            rest_y_ = gy;
            rest_ms_ = now_ms;
            gesture_ = GestureState::pending_tap;
            only_stops_ = touch_camera_.stop();  // a tap on a map that glides is not for what passes under it
            active_pointers_ = 1;
            cursor_x_ = static_cast<std::int32_t>(std::lround(gx));
            cursor_y_ = static_cast<std::int32_t>(std::lround(gy));
        } else if (active_pointers_ == 1 && pointer_id != p0_id_) {
            // Release a drag and enter 2-finger pinch / 2-finger tap right-click. The latter only right after the
            // first finger, not after it dragged the map or rested on a tile.
            const bool tap = gesture_ == GestureState::pending_tap;
            if (gesture_ == GestureState::panning) end_drag_locked(cursor_x_, cursor_y_, static_cast<std::uint32_t>(now_ms));
            p1_id_ = pointer_id;
            p1_start_x_ = p1_x_ = gx;
            p1_start_y_ = p1_y_ = gy;
            p1_down_ms_ = now_ms;
            pinch_start_dist_ = pinch_distance_locked();
            pinch_steps_ = 0;
            pinch_moved_ = !tap;
            gesture_ = GestureState::two_finger;
            active_pointers_ = 2;
            if (pinch_moved_) hold_camera_locked(now_ms);
        }
    }

    void on_touch_move(int pointer_id, float gx, float gy, std::uint64_t now_ms) {
        std::lock_guard<std::mutex> lock(mu_);
        if (pointer_id == p0_id_) {
            p0_x_ = gx;
            p0_y_ = gy;
        } else if (pointer_id == p1_id_) {
            p1_x_ = gx;
            p1_y_ = gy;
        } else {
            return;
        }

        if (active_pointers_ == 1) {
            const float dist = std::hypot(p0_x_ - p0_start_x_, p0_y_ - p0_start_y_);
            const std::int32_t ix = static_cast<std::int32_t>(std::lround(p0_x_));
            const std::int32_t iy = static_cast<std::int32_t>(std::lround(p0_y_));
            // The map moves with the finger from here on, also after a rest that showed a tooltip, and without
            // a jump over the way that made it a drag.
            if ((gesture_ == GestureState::pending_tap || gesture_ == GestureState::hovering) &&
                dist >= hex_cfg_.drag_threshold_px && now_ms >= p0_down_ms_ + hex_cfg_.drag_delay_ms) {
                gesture_ = GestureState::panning;
                hold_camera_locked(now_ms);
                push_drag_move_locked(ix, iy, static_cast<std::uint32_t>(now_ms));
                emit_mouse_btn_locked(kDragButton, true, ix, iy, static_cast<std::uint32_t>(now_ms));
                queue_.back().map_drag = true;
                drag_from_x_ = ix;
                drag_from_y_ = iy;
                drag_went_far_ = false;
                return;
            }
            // A finger that slowly starts to move the map does not rest.
            if (std::hypot(p0_x_ - rest_x_, p0_y_ - rest_y_) >= hex_cfg_.drag_threshold_px * 0.35f) {
                rest_x_ = p0_x_;
                rest_y_ = p0_y_;
                rest_ms_ = now_ms;
            }
            // Until then nothing on the map reacts, and while it moves no tile under the finger lights up.
            touch_camera_.move({p0_x_, p0_y_}, 0.0f, now_ms);
            if (gesture_ != GestureState::panning) return;
            push_drag_move_locked(ix, iy, static_cast<std::uint32_t>(now_ms));
        } else if (active_pointers_ == 2) {
            const float dist = pinch_distance_locked();
            if (!pinch_moved_ && (std::hypot(p0_x_ - p0_start_x_, p0_y_ - p0_start_y_) >= hex_cfg_.drag_threshold_px ||
                                  std::hypot(p1_x_ - p1_start_x_, p1_y_ - p1_start_y_) >= hex_cfg_.drag_threshold_px)) {
                pinch_moved_ = true;
                hold_camera_locked(now_ms);
            }
            if (camera_known_) {
                touch_camera_.move(pinch_middle_locked(), dist, now_ms);
                return;
            }
            // Without the game's camera there is its wheel, which takes whole steps only. The map's size follows the
            // distance between the fingers, however many events that takes; more than half a step, so that a trembling finger does nothing.
            const float level = std::log(dist / pinch_start_dist_) / std::log(hex_cfg_.pinch_step);
            while (std::fabs(level - static_cast<float>(pinch_steps_)) >= 0.6f) {
                const int step = level > static_cast<float>(pinch_steps_) ? 1 : -1;
                pinch_steps_ += step;
                const std::int32_t mx = static_cast<std::int32_t>(std::lround((p0_x_ + p1_x_) * 0.5f));
                const std::int32_t my = static_cast<std::int32_t>(std::lround((p0_y_ + p1_y_) * 0.5f));
                const std::uint32_t wp = (static_cast<std::uint32_t>(static_cast<std::int16_t>(120 * step)) << 16U) |
                                         current_mouse_wparam_locked();
                queue_.push_back({hwnd_, wm::kMouseWheel, wp, pack_xy(mx, my),
                                  static_cast<std::uint32_t>(now_ms), mx, my});
            }
        }
    }

    // Call periodically (e.g. every frame) so a stationary finger triggers hover-tooltip at `hover_hold_ms`.
    void tick_hover(std::uint64_t now_ms) {
        std::lock_guard<std::mutex> lock(mu_);
        if (active_pointers_ == 1 && gesture_ == GestureState::pending_tap &&
            now_ms >= rest_ms_ && (now_ms - rest_ms_) >= hex_cfg_.hover_hold_ms) {
            gesture_ = GestureState::hovering;
            const std::int32_t ix = static_cast<std::int32_t>(std::lround(p0_x_));
            const std::int32_t iy = static_cast<std::int32_t>(std::lround(p0_y_));
            cursor_x_ = ix;
            cursor_y_ = iy;
            queue_.push_back({hwnd_, wm::kMouseMove, 0U, pack_xy(ix, iy), static_cast<std::uint32_t>(now_ms), ix, iy});
        }
    }

    void on_touch_up(int pointer_id, float gx, float gy, std::uint64_t now_ms) {
        std::lock_guard<std::mutex> lock(mu_);
        const std::int32_t ix = static_cast<std::int32_t>(std::lround(gx));
        const std::int32_t iy = static_cast<std::int32_t>(std::lround(gy));

        if (pointer_id != p0_id_ && pointer_id != p1_id_) return;  // a third finger
        if (active_pointers_ == 2) {
            if (!pinch_moved_ && !only_stops_ && now_ms < p1_down_ms_ + hex_cfg_.hover_hold_ms) {
                // 2-finger quick tap -> instant right-click (equip / loot / move / cancel).
                const std::int32_t rx = static_cast<std::int32_t>(std::lround(p0_x_));
                const std::int32_t ry = static_cast<std::int32_t>(std::lround(p0_y_));
                emit_tap_locked(1, rx, ry, static_cast<std::uint32_t>(now_ms));
                pinch_moved_ = true;  // Prevent duplicate right-click when 2nd finger lifts.
            }
            active_pointers_ = 1;
            if (pointer_id == p0_id_) {
                p0_id_ = p1_id_;
                p0_x_ = p1_x_;
                p0_y_ = p1_y_;
            }
            p1_id_ = -1;
            pinch_end_ms_ = now_ms;
            gesture_ = GestureState::consumed;
            if (touch_camera_.held()) hold_camera_locked(now_ms);  // the finger that stays goes on moving the map
            return;
        }

        if (active_pointers_ == 1 && pointer_id == p0_id_) {
            const float dist = std::hypot(gx - p0_start_x_, gy - p0_start_y_);
            // A tap whose end arrives late, on a slow frame, is still a tap although the tile info is there already.
            const bool tap = gesture_ == GestureState::pending_tap ||
                             (gesture_ == GestureState::hovering && now_ms < rest_ms_ + hex_cfg_.hover_hold_ms);
            if (tap && dist < hex_cfg_.drag_threshold_px && !only_stops_) {
                emit_tap_locked(0, ix, iy, static_cast<std::uint32_t>(now_ms));
            } else if (gesture_ == GestureState::panning) {
                end_drag_locked(ix, iy, static_cast<std::uint32_t>(now_ms));
            }
            // The fingers of a pinch rarely leave together: the second one throws nothing.
            touch_camera_.release(now_ms, pinch_end_ms_ != 0U && now_ms < pinch_end_ms_ + kPinchEndMs);
            pinch_end_ms_ = 0U;
            // Note: `GestureState::hovering` intentionally emits NO click on release!
            cursor_x_ = ix;
            cursor_y_ = iy;
            push_off_world_locked(static_cast<std::uint32_t>(now_ms));
            active_pointers_ = 0;
            p0_id_ = -1;
            gesture_ = GestureState::idle;
        }
    }

    // The system took the gesture away (ACTION_CANCEL): release what is held, never click.
    void on_touch_cancel(std::uint64_t now_ms) {
        std::lock_guard<std::mutex> lock(mu_);
        if (gesture_ == GestureState::panning) end_drag_locked(cursor_x_, cursor_y_, static_cast<std::uint32_t>(now_ms));
        (void)touch_camera_.stop();
        push_off_world_locked(static_cast<std::uint32_t>(now_ms));
        reset_gesture_locked();
    }

    // New session or lost focus: nothing is held any more.
    void reset() {
        std::lock_guard<std::mutex> lock(mu_);
        queue_.clear();
        map_drag_ = tap_ = false;
        landing_.reset();
        touch_camera_.forget();
        camera_known_ = false;
        vk_down_.fill(false);
        reset_gesture_locked();
    }

    // --- Guest USER32 queries ---
    [[nodiscard]] bool peek_message(Win32Msg& out, bool remove) {
        std::lock_guard<std::mutex> lock(mu_);
        if (queue_.empty()) return false;
        // The game takes all messages at once and then asks where the pointer is: see `begin_frame`.
        const Win32Msg& next = queue_.front();
        if (is_mouse(next) && (next.over_page != over_page_ || frames_since_mouse_ < next.after_frames)) return false;
        out = next;
        if (remove) {
            if (is_mouse(next)) {
                frames_since_mouse_ = 0U;
                map_drag_ = next.map_drag;
                tap_ = next.tap;
            }
            queue_.pop_front();
        }
        return true;
    }

    // Once per frame, after the game took its messages and before it acts on them. Returns whether the
    // pointer is off the game's world for the rest of this frame and for the messages of the next one.
    bool begin_frame() {
        std::lock_guard<std::mutex> lock(mu_);
        if (frames_since_mouse_ < 255U) ++frames_since_mouse_;
        if (!queue_.empty() && is_mouse(queue_.front()) && frames_since_mouse_ >= queue_.front().after_frames) {
            const Win32Msg& next = queue_.front();
            if (over_page_ && !next.over_page) {
                // The game takes this message only in the next frame, and until then would see the pointer where
                // it was before, such as on the tile of the last tap.
                landing_ = std::array<std::int32_t, 2>{next.pt_x, next.pt_y};
                map_drag_ = next.map_drag;
                tap_ = next.tap;
            }
            over_page_ = next.over_page;
        }
        return over_page_;
    }

    // After `begin_frame`: where the pointer came back to the game's world, if it did in this frame.
    [[nodiscard]] std::optional<std::array<std::int32_t, 2>> take_landing() {
        std::lock_guard<std::mutex> lock(mu_);
        return std::exchange(landing_, std::nullopt);
    }

    // Whether the pointer is only that of a finger that taps or moves the map: no tile under it is marked then.
    [[nodiscard]] bool marks_no_tile() const {
        std::lock_guard<std::mutex> lock(mu_);
        return (map_drag_ || tap_ || touch_camera_.held()) && !over_page_;
    }

    // Whether a finger moves the map in this frame.
    [[nodiscard]] bool map_drag() const {
        std::lock_guard<std::mutex> lock(mu_);
        return map_drag_ && !over_page_;
    }

    // Once per frame with the game's camera: where the fingers want it, if they do. `touch_camera_done` then
    // takes what the game made of it.
    [[nodiscard]] std::optional<PadCamera> touch_camera(const PadCamera& game, float least, float most, float seconds) {
        std::lock_guard<std::mutex> lock(mu_);
        camera_known_ = true;
        const bool drags = map_drag_ || std::any_of(queue_.begin(), queue_.end(), [](const Win32Msg& m) { return m.map_drag; });
        return touch_camera_.frame(game, least, most, seconds, drags);
    }
    // The game shows another scene, or none.
    void touch_camera_forget() {
        std::lock_guard<std::mutex> lock(mu_);
        touch_camera_.forget();
    }
    void touch_camera_done(const PadCamera& is) {
        std::lock_guard<std::mutex> lock(mu_);
        touch_camera_.done(is);
    }

    [[nodiscard]] std::size_t pending_count() const {
        std::lock_guard<std::mutex> lock(mu_);
        return queue_.size();
    }

    [[nodiscard]] bool is_vk_down(std::uint32_t vk) const noexcept {
        std::lock_guard<std::mutex> lock(mu_);
        return vk < vk_down_.size() ? vk_down_[vk] : false;
    }

    void cursor_pos(std::int32_t& x, std::int32_t& y) const noexcept {
        std::lock_guard<std::mutex> lock(mu_);
        x = cursor_x_;
        y = cursor_y_;
    }

private:
    enum class GestureState { idle, pending_tap, hovering, panning, two_finger, consumed };

    static constexpr int kDragButton = 0;  // the game's "Drag with Mouse" (its default) holds the left button

    // The game acts on a click after it asked where the pointer is, so the pointer must stay for that
    // whole frame: with fewer than two, every tap on the map was ignored.
    static constexpr std::uint8_t kFramesToLeave = 3U;

    static constexpr std::uint64_t kPinchEndMs = 150U;

    static bool is_mouse(const Win32Msg& m) noexcept {
        return m.message >= wm::kMouseMove && m.message <= wm::kMouseWheel;
    }

    void push_drag_move_locked(std::int32_t x, std::int32_t y, std::uint32_t t) {
        cursor_x_ = x;
        cursor_y_ = y;
        if (gesture_ == GestureState::panning && std::hypot(static_cast<float>(x - drag_from_x_),
                                                            static_cast<float>(y - drag_from_y_)) >= hex_cfg_.drag_threshold_px) {
            drag_went_far_ = true;
        }
        queue_.push_back({hwnd_, wm::kMouseMove, current_mouse_wparam_locked(), pack_xy(x, y), t, x, y});
        queue_.back().map_drag = true;
    }

    // A button that goes down and up at one place is a click to the game. After a drag that ended as soon as it
    // had begun, the map therefore first moves by the way that made it a drag, as far as the finger went.
    void end_drag_locked(std::int32_t x, std::int32_t y, std::uint32_t t) {
        if (x != cursor_x_ || y != cursor_y_) push_drag_move_locked(x, y, t);
        if (!drag_went_far_) {
            const float way_x = static_cast<float>(drag_from_x_) - p0_start_x_;
            const float way_y = static_cast<float>(drag_from_y_) - p0_start_y_;
            float dx = static_cast<float>(x - drag_from_x_) + way_x;
            float dy = static_cast<float>(y - drag_from_y_) + way_y;
            if (std::hypot(dx, dy) < hex_cfg_.drag_threshold_px) {  // the finger went back: still not a click
                const float longer = (hex_cfg_.drag_threshold_px + 1.0f) / std::max(1.0f, std::hypot(way_x, way_y));
                dx = way_x * longer;
                dy = way_y * longer;
            }
            push_drag_move_locked(drag_from_x_ + static_cast<std::int32_t>(std::lround(dx)),
                                  drag_from_y_ + static_cast<std::int32_t>(std::lround(dy)), t);
        }
        emit_mouse_btn_locked(kDragButton, false, cursor_x_, cursor_y_, t);
        queue_.back().map_drag = true;
        if (!drag_went_far_) queue_.back().after_frames = 1U;
    }

    void push_off_world_locked(std::uint32_t t) {
        queue_.push_back({hwnd_, wm::kMouseMove, current_mouse_wparam_locked(), pack_xy(cursor_x_, cursor_y_), t,
                          cursor_x_, cursor_y_, true, kFramesToLeave});
    }

    // Not below 40: the ratio of two tiny distances says nothing.
    float pinch_distance_locked() const noexcept {
        return std::max(40.0f, std::hypot(p1_x_ - p0_x_, p1_y_ - p0_y_));
    }

    PadPoint pinch_middle_locked() const noexcept { return {(p0_x_ + p1_x_) * 0.5f, (p0_y_ + p1_y_) * 0.5f}; }

    void hold_camera_locked(std::uint64_t now_ms) {
        if (active_pointers_ == 2) touch_camera_.hold(pinch_middle_locked(), pinch_distance_locked(), now_ms);
        else touch_camera_.hold({p0_x_, p0_y_}, 0.0f, now_ms);
    }

    void reset_gesture_locked() noexcept {
        active_pointers_ = 0;
        p0_id_ = p1_id_ = -1;
        gesture_ = GestureState::idle;
    }

    std::uint32_t current_mouse_wparam_locked() const noexcept {
        std::uint32_t wp = 0U;
        if (vk_down_[0x01]) wp |= 0x0001U;  // MK_LBUTTON
        if (vk_down_[0x02]) wp |= 0x0002U;  // MK_RBUTTON
        if (vk_down_[0x10]) wp |= 0x0004U;  // MK_SHIFT
        if (vk_down_[0x11]) wp |= 0x0008U;  // MK_CONTROL
        if (vk_down_[0x04]) wp |= 0x0010U;  // MK_MBUTTON
        return wp;
    }

    // A finger has no pointer before it lands: the game finds the tile in one frame and is clicked in the next.
    void emit_tap_locked(int btn, std::int32_t x, std::int32_t y, std::uint32_t t, bool finger = true) {
        queue_.push_back({hwnd_, wm::kMouseMove, 0U, pack_xy(x, y), t, x, y});
        queue_.back().tap = finger;
        for (const bool down : {true, false}) {
            emit_mouse_btn_locked(btn, down, x, y, t);
            queue_.back().after_frames = 1U;
            queue_.back().tap = finger;
        }
    }

    void emit_mouse_btn_locked(int btn, bool down, std::int32_t x, std::int32_t y, std::uint32_t t) {
        cursor_x_ = x;
        cursor_y_ = y;
        std::uint32_t msg = wm::kLButtonDown;
        if (btn == 0) { vk_down_[0x01] = down; msg = down ? wm::kLButtonDown : wm::kLButtonUp; }
        else if (btn == 1) { vk_down_[0x02] = down; msg = down ? wm::kRButtonDown : wm::kRButtonUp; }
        else { vk_down_[0x04] = down; msg = down ? wm::kMButtonDown : wm::kMButtonUp; }
        queue_.push_back({hwnd_, msg, current_mouse_wparam_locked(), pack_xy(x, y), t, x, y});
    }

    mutable std::mutex mu_;
    std::uint32_t hwnd_ = 0x00010001U;
    HexGestureConfig hex_cfg_{};
    std::array<bool, 256> vk_down_{};
    std::int32_t cursor_x_ = 0;
    std::int32_t cursor_y_ = 0;
    std::deque<Win32Msg> queue_;
    bool over_page_ = false;
    bool map_drag_ = false;
    bool tap_ = false;
    std::optional<std::array<std::int32_t, 2>> landing_{};
    std::uint8_t frames_since_mouse_ = 255U;

    int active_pointers_ = 0;
    int p0_id_ = -1;
    int p1_id_ = -1;
    float p0_start_x_ = 0.0f, p0_start_y_ = 0.0f;
    float p0_x_ = 0.0f, p0_y_ = 0.0f;
    float p1_start_x_ = 0.0f, p1_start_y_ = 0.0f;
    std::uint64_t p1_down_ms_ = 0U;
    std::uint64_t pinch_end_ms_ = 0U;  // when one of two fingers left
    float p1_x_ = 0.0f, p1_y_ = 0.0f;
    std::uint64_t p0_down_ms_ = 0U;
    float rest_x_ = 0.0f, rest_y_ = 0.0f;  // where the finger lies still, and since when
    std::uint64_t rest_ms_ = 0U;
    std::int32_t drag_from_x_ = 0, drag_from_y_ = 0;  // where the button went down
    bool drag_went_far_ = false;
    float pinch_start_dist_ = 40.0f;
    int pinch_steps_ = 0;  // wheel steps sent since the second finger landed
    bool pinch_moved_ = false;
    TouchCamera touch_camera_;
    bool camera_known_ = false;  // the game's thread asks for the camera
    bool only_stops_ = false;    // the finger landed on a map that was gliding
    GestureState gesture_ = GestureState::idle;
};

}  // namespace obs::recomp::shim
