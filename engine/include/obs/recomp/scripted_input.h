// Deterministic Scripted-Input Driver for headless/GLES soak tests (`obs::recomp::shim`,
// ported from OpenWSE2 `scripted_input.h`).
//
// Parses a line-oriented script (`wait`, `move`, `click`, `rclick`, `key_tap`, `key_down`,
// `key_up`, `wheel`, `stop`) and feeds deterministic events into `InputHub` once per frame.

#pragma once

#include <cctype>
#include <cstdint>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "obs/recomp/input_hub.h"

namespace obs::recomp::shim {

enum class ScriptOp : std::uint8_t {
    wait_frames = 0,
    move,
    click,
    rclick,
    key_down,
    key_up,
    key_tap,
    wheel,
    stop,
};

struct ScriptStep {
    ScriptOp op = ScriptOp::wait_frames;
    int a = 0;
    int b = 0;
    std::uint16_t vk = 0U;
};

class ScriptedInputDriver {
public:
    static std::uint16_t parse_vk(std::string_view token) noexcept {
        std::string u;
        u.reserve(token.size());
        for (char c : token) u.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
        if (u.size() == 1U) {
            const char c = u[0];
            if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) return static_cast<std::uint16_t>(c);
        }
        if (u == "SPACE") return 0x20U;
        if (u == "ENTER" || u == "RETURN") return 0x0DU;
        if (u == "ESC" || u == "ESCAPE") return 0x1BU;
        if (u == "TAB") return 0x09U;
        if (u == "UP") return 0x26U;
        if (u == "DOWN") return 0x28U;
        if (u == "LEFT") return 0x25U;
        if (u == "RIGHT") return 0x27U;
        return 0U;
    }

    bool load_script(const std::string& text) {
        steps_.clear();
        pc_ = 0U;
        wait_remaining_ = 0;
        stopped_ = false;
        std::istringstream iss(text);
        std::string line;
        while (std::getline(iss, line)) {
            const auto hash = line.find('#');
            if (hash != std::string::npos) line.resize(hash);
            std::istringstream ls(line);
            std::string cmd;
            if (!(ls >> cmd)) continue;
            for (char& c : cmd) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            ScriptStep st{};
            if (cmd == "wait") {
                st.op = ScriptOp::wait_frames;
                ls >> st.a;
            } else if (cmd == "move") {
                st.op = ScriptOp::move;
                ls >> st.a >> st.b;
            } else if (cmd == "click") {
                st.op = ScriptOp::click;
                ls >> st.a >> st.b;
            } else if (cmd == "rclick") {
                st.op = ScriptOp::rclick;
                ls >> st.a >> st.b;
            } else if (cmd == "key_down" || cmd == "key_up" || cmd == "key_tap") {
                std::string tok;
                if (!(ls >> tok)) return false;
                st.vk = parse_vk(tok);
                if (st.vk == 0U) return false;
                st.op = cmd == "key_down" ? ScriptOp::key_down
                                          : (cmd == "key_up" ? ScriptOp::key_up : ScriptOp::key_tap);
            } else if (cmd == "wheel") {
                st.op = ScriptOp::wheel;
                ls >> st.a;
            } else if (cmd == "stop") {
                st.op = ScriptOp::stop;
            } else {
                return false;
            }
            steps_.push_back(st);
        }
        return true;
    }

    // Executes one frame worth of scripted input against `hub`. Returns false once `stop` or EOF reached.
    bool tick_frame(InputHub& hub) {
        if (stopped_) return false;
        if (wait_remaining_ > 0) {
            --wait_remaining_;
            return true;
        }
        while (pc_ < steps_.size()) {
            const ScriptStep& st = steps_[pc_++];
            switch (st.op) {
                case ScriptOp::wait_frames:
                    if (st.a > 1) wait_remaining_ = st.a - 1;
                    return true;
                case ScriptOp::move:
                    hub.push_mouse_move(st.a, st.b);
                    break;
                case ScriptOp::click:
                    hub.push_mouse_move(st.a, st.b);
                    hub.push_mouse_button(0, true, st.a, st.b);
                    hub.push_mouse_button(0, false, st.a, st.b);
                    break;
                case ScriptOp::rclick:
                    hub.push_mouse_move(st.a, st.b);
                    hub.push_mouse_button(1, true, st.a, st.b);
                    hub.push_mouse_button(1, false, st.a, st.b);
                    break;
                case ScriptOp::key_down:
                    hub.push_key(st.vk, true);
                    break;
                case ScriptOp::key_up:
                    hub.push_key(st.vk, false);
                    break;
                case ScriptOp::key_tap:
                    hub.push_key(st.vk, true);
                    hub.push_key(st.vk, false);
                    break;
                case ScriptOp::wheel: {
                    std::int32_t cx = 0, cy = 0;
                    hub.cursor_pos(cx, cy);
                    hub.push_mouse_wheel(st.a, cx, cy);
                    break;
                }
                case ScriptOp::stop:
                    stopped_ = true;
                    return false;
            }
        }
        return false;
    }

    [[nodiscard]] bool stopped() const noexcept { return stopped_ || pc_ >= steps_.size(); }
    [[nodiscard]] std::size_t step_count() const noexcept { return steps_.size(); }

private:
    std::vector<ScriptStep> steps_;
    std::size_t pc_ = 0U;
    int wait_remaining_ = 0;
    bool stopped_ = false;
};

}  // namespace obs::recomp::shim
