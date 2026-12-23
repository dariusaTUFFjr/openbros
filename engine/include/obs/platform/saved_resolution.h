#pragma once

// The game keeps the screen size in its settings file, and places its camera by that one. When the app gives it
// another size, because the phone, the window or the zoom changed, taps on the map would land beside the finger.

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <ios>

namespace obs::platform {

// Writes the size into `config.cfg`. Returns whether the file was changed: a file that does not look as expected
// stays as it is, and without a file the game asks for the size itself.
inline bool update_saved_resolution(const std::filesystem::path& config, std::uint32_t width, std::uint32_t height) {
    constexpr std::streamoff kSize = 10;  // width, height, bits per pixel
    std::fstream f(config, std::ios::binary | std::ios::in | std::ios::out);
    std::uint32_t saved[3] = {};
    char raw[sizeof(saved)] = {};
    if (!f.seekg(kSize) || !f.read(raw, sizeof(raw))) return false;
    std::memcpy(saved, raw, sizeof(raw));
    const auto plausible = [](std::uint32_t v) { return v >= 320U && v <= 16384U; };
    if (!plausible(saved[0]) || !plausible(saved[1]) || saved[2] != 32U) return false;
    if (!plausible(width) || !plausible(height) || (saved[0] == width && saved[1] == height)) return false;
    saved[0] = width;
    saved[1] = height;
    std::memcpy(raw, saved, sizeof(raw));
    f.seekp(kSize);
    f.write(raw, static_cast<std::streamsize>(2U * sizeof(std::uint32_t)));
    f.flush();
    return static_cast<bool>(f);
}

}  // namespace obs::platform
