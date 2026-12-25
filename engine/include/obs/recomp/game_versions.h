// The versions of `BattleBrothers.exe` whose code was looked at. Whatever uses a fixed address in the game asks
// here first: in any other version something else lies there.

#pragma once

#include <cstdint>

namespace obs::recomp {

inline constexpr std::uint64_t kGame1518 = 7527730520132145982ULL;   // GOG 1.5.1.8, `content_hash64` of the file
inline constexpr std::uint64_t kGame1523 = 10080614720492504614ULL;  // GOG 1.5.2.3

[[nodiscard]] constexpr bool known_game(std::uint64_t exe_hash) noexcept {
    return exe_hash == kGame1518 || exe_hash == kGame1523;
}

// `zip_find_entry` in both versions: `native_archive.h` takes its place.
inline constexpr std::uint32_t kFindArchiveEntry = 0x0042EBF0U;

// `SQVM::Get` in 1.5.2.3: `native_script_get.h` takes its place.
inline constexpr std::uint32_t kScriptGet = 0x0058F110U;

}  // namespace obs::recomp
