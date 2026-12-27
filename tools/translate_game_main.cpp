// The translator as a program of its own. The Android app carries it as `libobs_translate.so` and runs it to
// prepare the game on the phone; the options are those that `m2_headless_boot` has on the PC.

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <string>
#include <vector>

#if defined(__aarch64__) && defined(__linux__)
#include <sys/auxv.h>
#endif

#include "lift32.h"
#include "translate_game.h"

#include "obs/platform/processor.h"

namespace {

int run(int argc, char** argv) {
    obs::recomp::TranslateOptions options;
    options.arm64 = true;
    for (int i = 2; i + 1 < argc; i += 2) {
        const std::string name = argv[i];
        if (name == "--cache") options.dir = argv[i + 1];
        else if (name == "--reuse") options.reuse_dir = argv[i + 1];
        else if (name == "--opt") options.opt_level = std::clamp(std::atoi(argv[i + 1]), 0, 2);
        else if (name == "--jobs") options.jobs = static_cast<std::size_t>(std::clamp(std::atoi(argv[i + 1]), 1, 32));
    }
    if (argc < 2 || options.dir.empty()) {
        std::fprintf(stderr, "Usage: %s <game folder> --cache <folder> [--reuse <folder>] [--opt 0..2] [--jobs n]\n", argv[0]);
        return 1;
    }
    if (!obs::platform::processor_is_new_enough()) {  // before minutes of work for nothing
        std::fprintf(stderr, "ERROR: %s\n", obs::platform::kProcessorTooOld);
        return 3;
    }
    std::error_code ec;
    std::filesystem::create_directories(options.dir, ec);
    if (ec) {
        std::fprintf(stderr, "ERROR: cannot make %s\n", options.dir.c_str());
        return 1;
    }
    obs::recomp::set_code_target(obs::recomp::portable_android_target());

    std::vector<obs::recomp::GameImage> images(std::size(obs::recomp::kGameImages));
    std::vector<const obs::recomp::GameImage*> all;
    for (std::size_t i = 0U; i < images.size(); ++i) {
        std::string err;
        if (!obs::recomp::load_game_image(std::string(argv[1]) + "/win32", obs::recomp::kGameImages[i], images[i], &err)) {
            std::fprintf(stderr, "ERROR: %s\n", err.c_str());
            return 2;
        }
        all.push_back(&images[i]);
    }
    if (!obs::recomp::translate_game(all, options)) return 4;
    std::printf("[done]\n");
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    try {
        return run(argc, argv);
    } catch (const std::exception& e) {  // a full storage, for example
        std::fprintf(stderr, "ERROR: %s\n", e.what());
        return 4;
    }
}
