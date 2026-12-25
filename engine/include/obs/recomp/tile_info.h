// The game shows what is on a tile when the pointer enters it. A finger that moves the map or taps passes over tiles
// too, but only one that rests asks about them.

#pragma once

#include <string>
#include <string_view>

namespace obs::recomp::shim {

class TileInfo {
public:
    static constexpr std::string_view kLeaveTile = R"(["TooltipScreen","TooltipModule","mouseLeaveTile",null])";

    // Whether the page gets this event of the game. `busy`: a finger moves the map or taps.
    [[nodiscard]] bool pass(std::string_view name, std::string_view args, bool busy) {
        constexpr std::string_view kModule = R"(["TooltipScreen","TooltipModule",")";
        if (name != "callFromSQ" || args.substr(0U, kModule.size()) != kModule) return true;
        args.remove_prefix(kModule.size());
        const auto is = [args](std::string_view call) { return args.substr(0U, call.size()) == call; };
        if (is("mouseEnterTile\"") || is("mouseHoverTile\"")) {
            if (busy) return false;
            open_ = true;
        } else if (is("mouseLeaveTile\"") || is("hideTooltip\"")) {
            open_ = false;
        }
        return true;
    }

    // Once per frame: whether to send `kLeaveTile` now, because the finger that rested began to move the map.
    [[nodiscard]] bool must_close(bool busy) {
        if (!busy || !open_) return false;
        open_ = false;
        return true;
    }

private:
    bool open_ = false;
};

}  // namespace obs::recomp::shim
