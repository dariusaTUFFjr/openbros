#include "translate_game.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <new>
#include <set>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#endif
#if defined(__linux__)
#include <csignal>
#include <sys/prctl.h>
#endif

#include "discover32.h"
#include "lift32.h"
#include "module_reuse.h"
#include "obs/recomp/game_versions.h"
#include "obs/recomp/runtime.h"

namespace obs::recomp {
namespace {

constexpr std::size_t kBatchSize = 512U;
constexpr const char* kOldSuffix = ".old";  // a module of an earlier translator, until its part is done

bool read_file(const std::string& path, std::vector<std::uint8_t>& out) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return false;
    const auto size = f.tellg();
    if (size <= 0) return false;
    out.resize(static_cast<std::size_t>(size));
    f.seekg(0);
    return static_cast<bool>(f.read(reinterpret_cast<char*>(out.data()), size));
}

bool write_file(const std::string& path, const std::vector<char>& bytes) {
    std::ofstream f(path, std::ios::binary);
    if (!f) return false;
    f.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    f.close();
    return static_cast<bool>(f);
}

ImageView32 view_of(const GameImage& image) {
    auto [lo, hi] = text_range32(image.img, image.base);
    return ImageView32(image.mapped.data(), image.base, image.mapped.size(), lo, hi);
}

// One image that is not finished yet.
struct Work {
    const GameImage* image = nullptr;
    ImageView32 view;
    std::set<std::uint32_t> entries;
    std::vector<std::uint32_t> all;  // with the addresses that are taken inside other functions
    ImageInfo32 info{};
    std::size_t parts = 0U;

    explicit Work(const GameImage& source) : image(&source), view(view_of(source)) {}
};

// Whether the flags may stay private to a function: none of the images reads them across a call. For the GOG
// 1.5.1.8 files every hit was looked at: tables mistaken for code, `pushfd` in crash reports, and `_chkesp`, which
// only debug builds call. 1.5.2.3 has the same hits: its code differs in data addresses and one constant. Other
// files must have no hit at all.
bool flags_stay_private(const std::vector<const GameImage*>& images) {
    constexpr std::array<std::uint64_t, 2> kReviewed = {0x6FF61319CBFBE18AULL,   // 1.5.1.8
                                                        0xFF39149CB9B75B92ULL};  // 1.5.2.3
    std::size_t crossing = 0U;
    std::uint64_t fingerprint = 0xCBF29CE484222325ULL;
    const auto mix = [&fingerprint](std::uint64_t v) { fingerprint = (fingerprint ^ v) * 0x100000001B3ULL; };
    for (const GameImage* image : images) {
        mix(image->content_hash);
        const ImageView32 view = view_of(*image);
        std::set<std::uint32_t> interior;
        const auto entries = collect_function_entries32(view, image->img, image->base, &interior);
        std::set<std::uint32_t> all = entries;
        all.insert(interior.begin(), interior.end());
        Discoverer32 disc(view);
        for (const std::uint32_t va : all) {
            if (!flags_cross_calls(disc.discover(va, entries))) continue;
            ++crossing;
            mix(va);
        }
    }
    const bool fine = crossing == 0U || std::find(kReviewed.begin(), kReviewed.end(), fingerprint) != kReviewed.end();
    std::printf("[flags] %zu possible reader(s) across calls, fingerprint 0x%016llx: %s\n", crossing,
                static_cast<unsigned long long>(fingerprint),
                fine ? "flags stay private" : "not reviewed, flags are stored at calls");
    return fine;
}

// In one piece, also when several processes write.
void say_part(const std::string& path, const char* what = "[part] ") {
    const std::string line = what + std::filesystem::path(path).filename().string() + "\n";
    std::fwrite(line.data(), 1U, line.size(), stdout);
    std::fflush(stdout);
}

// The module gets its name when it is on disk: a sudden end must not leave a damaged file.
bool put_in_place(const std::string& tmp_so, const std::string& so_path) {
#if !defined(_WIN32)
    const int fd = ::open(tmp_so.c_str(), O_RDONLY);
    const bool synced = fd >= 0 && ::fsync(fd) == 0;
    if (fd >= 0) ::close(fd);
    if (!synced) return false;
#endif
    std::error_code ec;
    std::filesystem::rename(tmp_so, so_path, ec);
    if (ec) return false;
    std::filesystem::remove(so_path + kOldSuffix, ec);
    return true;
}

bool translate_part(const Work& work, std::size_t part, const std::string& so_path, const TranslateOptions& options) {
    const int opt_level = options.opt_level;
    const std::string& tag = work.image->tag;
    const std::size_t from = part * kBatchSize;
    const std::size_t to = std::min(from + kBatchSize, work.all.size());
    const std::vector<std::uint32_t> slice(work.all.begin() + static_cast<std::ptrdiff_t>(from),
                                           work.all.begin() + static_cast<std::ptrdiff_t>(to));
    Discoverer32 disc(work.view);
    Pe32Translator tr(work.info);
    tr.set_batch(static_cast<std::uint32_t>(part), static_cast<std::uint32_t>(work.parts));
    tr.declare(slice);
    for (const std::uint32_t va : slice) (void)tr.lift(disc.discover(va, work.entries));
    // Each of them stops the game when it is reached, so whoever prepares it should know.
    for (const auto& [what, times] : tr.report().unsupported) {
        std::fprintf(stderr, "WARN: %s part %zu: %zu instruction(s) not translated: %s\n", tag.c_str(), part, times,
                     what.c_str());
    }
    const std::string tmp_so = so_path + ".tmp";
    const std::string code_hash = tr.code_hash(opt_level);
    std::vector<std::string> made_before = {so_path + kOldSuffix};
    if (!options.reuse_dir.empty()) {
        made_before.push_back(options.reuse_dir + "/" + std::filesystem::path(so_path).filename().string());
    }
    for (const std::string& old : made_before) {
        if (!reuse_module(old, tmp_so, code_hash) || !put_in_place(tmp_so, so_path)) continue;
        say_part(so_path, "[kept] ");
        say_part(so_path);
        return true;
    }
    std::string err;
    std::vector<char> obj;
    if (!tr.emit_object(opt_level, obj, nullptr, &err)) {
        std::fprintf(stderr, "ERROR: emit_object %s part %zu: %s\n", tag.c_str(), part, err.c_str());
        return false;
    }
    const std::string obj_path = so_path + ".o";
    if (!write_file(obj_path, obj)) {
        std::fprintf(stderr, "ERROR: cannot write %s\n", obj_path.c_str());
        return false;
    }
    std::string link_log;
    if (!link_shared_object({obj_path}, tmp_so, &link_log)) {
        std::fprintf(stderr, "ERROR: lld %s part %zu: %s\n", tag.c_str(), part, link_log.c_str());
        return false;
    }
    std::error_code ec;
    std::filesystem::remove(obj_path, ec);
    if (!seal_module(tmp_so, code_hash) || !put_in_place(tmp_so, so_path)) return false;
    say_part(so_path);
    return true;
}

#if !defined(_WIN32)
// Runs `one(i)` for each part below `count` in several processes, each taking the next free one: cores differ in
// speed. What a process does not finish is left for the caller.
template <typename One>
void in_processes(std::size_t jobs, std::size_t count, const One& one) {
    void* shared = ::mmap(nullptr, sizeof(std::atomic<std::size_t>), PROT_READ | PROT_WRITE,
                          MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (shared == MAP_FAILED) return;
    auto* next = new (shared) std::atomic<std::size_t>(0U);
    std::fflush(stdout);
    std::fflush(stderr);
    std::vector<pid_t> children;
#if defined(__linux__)
    const pid_t parent = ::getpid();
#endif
    for (std::size_t j = 0U; j < jobs; ++j) {
        const pid_t pid = ::fork();
        if (pid == 0) {
#if defined(__linux__)
            ::prctl(PR_SET_PDEATHSIG, SIGKILL);  // whoever stops the translation stops all of it
            if (::getppid() != parent) ::_exit(1);
#endif
            for (std::size_t i = next->fetch_add(1U); i < count; i = next->fetch_add(1U)) {
                if (!one(i)) ::_exit(1);
            }
            ::_exit(0);
        }
        if (pid > 0) children.push_back(pid);
    }
    bool failed = children.empty();
    for (const pid_t pid : children) {
        int status = 0;
        pid_t ended = 0;
        do {
            ended = ::waitpid(pid, &status, 0);
        } while (ended < 0 && errno == EINTR);
        if (ended == pid && WIFSIGNALED(status)) {
            std::fprintf(stderr, "WARN: a translation job was ended by signal %d\n", WTERMSIG(status));
        }
        failed |= ended != pid || !WIFEXITED(status) || WEXITSTATUS(status) != 0;
    }
    if (failed) std::fprintf(stderr, "WARN: a translation job stopped early; finishing its files here\n");
    ::munmap(shared, sizeof(std::atomic<std::size_t>));
}
#endif

}  // namespace

bool load_game_image(const std::string& win32_dir, const GameImageSpec& spec, GameImage& out, std::string* error) {
    out.tag = spec.tag;
    out.base = spec.base;
    const std::string path = win32_dir + "/" + spec.file;
    std::vector<std::uint8_t> raw;
    std::string why;
    if (!read_file(path, raw)) {
        why = "cannot be read";
    } else if (parse_pe32(raw.data(), raw.size(), out.img, &why) &&
               validate_unencrypted_pe32(raw.data(), raw.size(), out.img, &why) &&
               map_pe32_image(raw.data(), raw.size(), out.img, out.base, out.mapped, &why)) {
        out.content_hash = content_hash64(raw.data(), raw.size());
        return true;
    }
    if (error != nullptr) *error = path + ": " + why;
    return false;
}

std::string module_path(const TranslateOptions& options, const std::string& tag, std::size_t part) {
    return options.dir + "/batch_" + tag + "_O" + std::to_string(options.opt_level) + "_" + std::to_string(part) + ".so";
}

bool translate_game(const std::vector<const GameImage*>& images, const TranslateOptions& options) {
    namespace fs = std::filesystem;
    std::vector<Work> todo;
    std::vector<std::string> done;  // parts of images that need nothing more
    for (const GameImage* image : images) {
        const std::string prefix = "batch_" + image->tag + "_O" + std::to_string(options.opt_level);
        // What the modules here were built from. With any other key, those that would change are rebuilt.
        const std::string key_path = options.dir + "/" + prefix + ".buildkey";
        const std::string key = std::to_string(image->content_hash) + " abi" + std::to_string(kTranslationAbi) +
                                " translator" + std::to_string(kTranslatorVersion) + (options.arm64 ? " arm64" : " host");
        std::string cached_key;
        if (std::ifstream kf(key_path); kf) std::getline(kf, cached_key);
        if (cached_key != key) {
            std::vector<fs::path> old;
            for (const auto& e : fs::directory_iterator(options.dir)) {
                const std::string n = e.path().filename().string();
                if (n == prefix + ".done" || (n.rfind(prefix + "_", 0) == 0 && e.path().extension() == ".so")) {
                    old.push_back(e.path());
                }
            }
            for (const auto& path : old) {
                if (path.extension() == ".so") fs::rename(path, path.string() + kOldSuffix); else fs::remove(path);
            }
            std::ofstream(key_path) << key << "\n";
        }
        if (fs::exists(options.dir + "/" + prefix + ".done")) {
            std::printf("[cache] %s: already translated\n", image->tag.c_str());
            for (const auto& e : fs::directory_iterator(options.dir)) {
                const std::string n = e.path().filename().string();
                if (n.rfind(prefix + "_", 0) == 0 && e.path().extension() == ".so") done.push_back(e.path().string());
            }
            continue;
        }
        todo.emplace_back(*image);
    }
    if (todo.empty()) return true;

    const bool private_flags = flags_stay_private(images);
    struct Part {
        const Work* work;
        std::size_t index;
    };
    std::vector<Part> parts;
    for (Work& work : todo) {
        const GameImage& image = *work.image;
        std::set<std::uint32_t> interior;
        work.entries = collect_function_entries32(work.view, image.img, image.base, &interior);
        work.all.assign(work.entries.begin(), work.entries.end());
        work.all.insert(work.all.end(), interior.begin(), interior.end());
        std::sort(work.all.begin(), work.all.end());
        work.parts = (work.all.size() + kBatchSize - 1U) / kBatchSize;
        std::printf("[compile] %s: %zu functions (%zu address-taken inside others) in %zu batch(es) (opt=O%d)\n",
                    image.tag.c_str(), work.all.size(), interior.size(), work.parts, options.opt_level);

        work.info.base = image.base;
        work.info.content_hash = image.content_hash;
        work.info.iat_begin = image.base + image.img.dirs[12].rva;
        work.info.iat_end = work.info.iat_begin + image.img.dirs[12].size;
        work.info.fast_nan = true;
        work.info.private_flags = private_flags;
        if (known_game(image.content_hash)) {
            // The Squirrel script engine, from the values that it counts the users of. Only one thread at a time
            // runs scripts: a worker does while a save loads, and the main thread waits for it (0x51eab0) on a
            // flag. The flag and the locks are read and written by code outside this range, which keeps x86's order
            // and so hands over all of the engine's memory.
            work.info.replaceable.push_back(kFindArchiveEntry);
            work.info.single_thread.emplace_back(image.content_hash == kGame1523 ? 0x005845B0U : 0x005857D0U,
                                                 0x005AC440U);
            // What turns the sprites and the ground in view into vertices, for the main thread alone: hundreds of
            // thousands of small writes a frame when the world map is zoomed out.
            if (image.content_hash == kGame1523) {
                work.info.replaceable.push_back(kScriptGet);
                work.info.single_thread.insert(work.info.single_thread.end(),
                                               {{0x005297F0U, 0x0052A618U},    // sprites
                                                {0x0052E0C0U, 0x0052E390U},    // the batch they go into
                                                {0x0052F260U, 0x0052F548U},    // a sorted list of them
                                                {0x00555200U, 0x00558818U},    // the ground
                                                {0x00559A00U, 0x00559B58U}});  // the objects of a piece of the map
            }
        }
        for (std::size_t i = 0U; i < work.parts; ++i) parts.push_back({&work, i});
    }
    std::printf("[parts] %zu\n", done.size() + parts.size());
    std::fflush(stdout);
    for (const std::string& path : done) say_part(path);

    std::vector<Part> open;
    for (const Part& part : parts) {
        const std::string path = module_path(options, part.work->image->tag, part.index);
        if (fs::exists(path)) say_part(path); else open.push_back(part);
    }
    const auto one = [&](std::size_t i) {
        const Part& part = open[i];
        const std::string path = module_path(options, part.work->image->tag, part.index);
        return fs::exists(path) || translate_part(*part.work, part.index, path, options);
    };
#if !defined(_WIN32)
    if (options.jobs > 1U && open.size() > 1U) in_processes(std::min(options.jobs, open.size()), open.size(), one);
#endif
    for (std::size_t i = 0U; i < open.size(); ++i) {
        if (!one(i)) return false;
    }
    for (const Work& work : todo) {
        const std::string prefix = "batch_" + work.image->tag + "_O" + std::to_string(options.opt_level);
        std::ofstream mark(options.dir + "/" + prefix + ".done");
        mark << "ok\n";
        mark.close();
        if (!mark) {
            std::fprintf(stderr, "ERROR: cannot write %s.done\n", prefix.c_str());
            return false;
        }
        // Those of parts that this version of the game does not have.
        std::vector<std::filesystem::path> left;
        for (const auto& entry : std::filesystem::directory_iterator(options.dir)) {
            const std::string name = entry.path().filename().string();
            if (name.rfind(prefix + "_", 0) == 0 && entry.path().extension() == kOldSuffix) {
                left.push_back(entry.path());
            }
        }
        for (const auto& path : left) std::filesystem::remove(path);
    }
    return true;
}

}  // namespace obs::recomp
