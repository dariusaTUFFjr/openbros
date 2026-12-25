// Translates the game's three programs into modules (`batch_<image>_O<n>_<part>.so`). Used on the PC and on the
// phone, so that both make the same files.

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "obs/recomp/pe32_image.h"

namespace obs::recomp {

struct GameImage {
    std::string tag;
    std::uint32_t base = 0U;
    Pe32Image img;
    std::vector<std::uint8_t> mapped;
    std::uint64_t content_hash = 0U;
};

struct GameImageSpec {
    const char* tag;
    const char* file;
    std::uint32_t base;
};
inline constexpr GameImageSpec kGameImages[] = {
    {"bb", "BattleBrothers.exe", 0x00400000U},
    {"msvcp140", "msvcp140.dll", 0x10000000U},
    {"vcruntime140", "vcruntime140.dll", 0x10100000U},
};

// Refuses packed and encrypted programs.
[[nodiscard]] bool load_game_image(const std::string& win32_dir, const GameImageSpec& spec, GameImage& out,
                                   std::string* error);

struct TranslateOptions {
    std::string dir;  // where the modules go; finished ones of an earlier, interrupted run are kept
    std::string reuse_dir;  // may have modules of an earlier translator: those that would be the same are taken over
    int opt_level = 1;
    std::size_t jobs = 1U;
    bool arm64 = false;  // for the names in the build key only: `set_code_target` chooses the processor
};

[[nodiscard]] std::string module_path(const TranslateOptions& options, const std::string& tag, std::size_t part);

// Says on the standard output what it does: "[parts] <count>" first, then "[part] <file>" for each finished one
// and "[kept] <file>" if it was taken over.
[[nodiscard]] bool translate_game(const std::vector<const GameImage*>& images, const TranslateOptions& options);

}  // namespace obs::recomp
