// The game shows what is on a tile when the pointer enters it. A finger that moves the map or taps passes over tiles
// too, but only one that rests asks about them. The game names a tile once and then only says that the pointer is still
// there, so a tile that was named while the finger was busy is named to the page later, when the finger rests.

#pragma once

#include <string>
#include <string_view>

namespace obs::recomp::shim {

class TileInfo {
public:
    static constexpr std::string_view kLeaveTile = R"(["TooltipScreen","TooltipModule","mouseLeaveTile",null])";

    // Hands an event of the game on to the page: `send(args)`. `busy`: a finger moves the map or taps.
    template <class Send>
    void pass(std::string_view name, std::string_view args, bool busy, Send&& send) {
        const std::string_view all = args;
        constexpr std::string_view kModule = R"(["TooltipScreen","TooltipModule",")";
        if (name != "callFromSQ" || args.substr(0U, kModule.size()) != kModule) {
            send(all);
            return;
        }
        args.remove_prefix(kModule.size());
        const auto is = [args](std::string_view call) { return args.substr(0U, call.size()) == call; };
        if (is("mouseEnterTile\"")) {
            tile_ = all;
            if (busy) return;
            open_ = true;
        } else if (is("mouseHoverTile\"")) {
            if (busy) return;
            if (!open_ && !tile_.empty()) {
                open_ = true;
                send(std::string_view(tile_));
            }
        } else if (is("mouseLeaveTile\"") || is("hideTooltip\"")) {
            open_ = false;
            tile_.clear();
        }
        send(all);
    }

    // Once per frame: whether to send `kLeaveTile` now, because the finger that rested began to move the map.
    [[nodiscard]] bool must_close(bool busy) {
        if (!busy || !open_) return false;
        open_ = false;
        return true;
    }

private:
    bool open_ = false;
    std::string tile_;  // how the game named the tile under the pointer
};

}  // namespace obs::recomp::shim
