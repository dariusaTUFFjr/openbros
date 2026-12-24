// M2 Headless Boot Harness for DRM-free GOG Battle Brothers:
//   1. Maps `BattleBrothers.exe` (0x00400000), `msvcp140.dll` (0x10000000), and
//      `vcruntime140.dll` (0x10100000) into the 4 GiB GuestArena (`arena_base` + `UXTW`).
//   2. Resolves inter-DLL IAT imports and binds all 433 external UCRT/Win32/GL/Coherent/irrKlang
//      imports with 0 unbound slots.
//   3. Translates all 3 images in cached `.so` batches (`--cache <dir>`).
//   4. Executes `vcruntime140` DllMain -> `msvcp140` DllMain -> `BattleBrothers.exe` entry point
//      until `wglCreateContext` (or exit/fault), printing full diagnostics.

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <csetjmp>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "code_loader.h"
#include "discover32.h"
#include "lift32.h"
#include "obs/audio/stereo_mixer.h"
#include "obs/graphics/gles32_backend.h"
#include "obs/recomp/cpu_state.h"
#include "obs/recomp/game_versions.h"
#include "obs/recomp/guest_arena.h"
#include "obs/recomp/guest_heap.h"
#include "obs/recomp/coherent_coui_loader.h"
#include "obs/recomp/native_crt.h"
#include "obs/recomp/native_archive.h"
#include "obs/recomp/native_image.h"
#include "obs/recomp/pe32_image.h"
#include "obs/recomp/runtime.h"
#include "obs/recomp/shim_coherent_uigt.h"
#include "obs/recomp/shim_irrklang.h"
#include "obs/recomp/shim_opengl32.h"
#include "obs/recomp/shim_ucrt32.h"
#include "obs/recomp/shim_win32.h"
#include "obs/recomp/teb32.h"

namespace {

bool read_file(const std::string& path, std::vector<std::uint8_t>& out) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return false;
    const auto sz = f.tellg();
    if (sz <= 0) return false;
    out.resize(static_cast<std::size_t>(sz));
    f.seekg(0);
    return static_cast<bool>(f.read(reinterpret_cast<char*>(out.data()), sz));
}

bool write_file(const std::string& path, const std::vector<char>& bytes) {
    std::ofstream f(path, std::ios::binary);
    if (!f) return false;
    f.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    return static_cast<bool>(f);
}

std::string lower_str(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

struct LoadedPe {
    std::string tag;
    std::uint32_t base = 0U;
    obs::recomp::Pe32Image img;
    std::vector<std::uint8_t> mapped;
    std::uint64_t content_hash = 0U;
    std::set<std::uint32_t> entries;
    std::unordered_map<std::string, std::uint32_t> exports_by_name;
    std::unordered_map<std::uint32_t, std::uint32_t> exports_by_ord;
};

}  // namespace

static void add_links(obs::recomp::Runtime& rt, const obs::recomp::LoadedCode& code) {
    const auto* rows = static_cast<const obs::recomp::LinkRow*>(code.symbol("obs_link_table"));
    const auto* count = static_cast<const std::uint64_t*>(code.symbol("obs_link_table_count"));
    if (rows != nullptr && count != nullptr) rt.add_links(rows, static_cast<std::size_t>(*count));
}

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr,
                     "Usage: %s <battle_brothers_install_dir> [--cache <dir>] [--opt 0..2] [--trace]\n",
                     argv[0]);
        return 1;
    }
    const std::string install_dir = argv[1];
    std::string cache_dir = "/root/openbros/m2_cache";
    int opt_level = 1;
    bool trace_imports = false;
    bool past_wgl = false;
    bool real_gl = false;
    bool emit_only = false;
    bool target_arm64 = false;
    std::size_t jobs = 1U;
    std::string dump_frame_path;
    std::string calls_path;
    std::size_t max_frames = 0U;
    for (int i = 2; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--cache" && i + 1 < argc) cache_dir = argv[++i];
        else if (a == "--opt" && i + 1 < argc) opt_level = std::atoi(argv[++i]);
        else if (a == "--jobs" && i + 1 < argc) jobs = static_cast<std::size_t>(std::clamp(std::atoi(argv[++i]), 1, 32));
        else if (a == "--trace") trace_imports = true;
        else if (a == "--past-wgl") past_wgl = true;
        else if (a == "--real-gl") real_gl = true;
        else if (a == "--emit-only") emit_only = true;
        else if (a == "--target" && i + 1 < argc) {
            const std::string t = argv[++i];
            if (t == "arm64" || t == "aarch64") {
                target_arm64 = true;
                emit_only = true;
            }
        }
        else if (a == "--calls" && i + 1 < argc) calls_path = argv[++i];
        else if (a == "--dump-frame" && i + 1 < argc) dump_frame_path = argv[++i];
        else if (a == "--max-frames" && i + 1 < argc) max_frames = static_cast<std::size_t>(std::atoi(argv[++i]));
    }
    if (target_arm64) {
        obs::recomp::set_code_target(obs::recomp::portable_android_target());
        std::printf("[target] Cross-emitting ARM64 Android ELF batches (aarch64-unknown-linux-android, +v8.2a,+rcpc)\n");
        std::fflush(stdout);
    }

    std::filesystem::create_directories(cache_dir);
    const std::string win32_dir = install_dir + "/win32";

    obs::recomp::GuestArena arena;
    std::string err;
    if (!arena.init(&err)) {
        std::fprintf(stderr, "ERROR: arena.init: %s\n", err.c_str());
        return 1;
    }
    obs::recomp::GuestHeap heap(arena);
    obs::recomp::Runtime rt(arena);
    obs::recomp::teb32::ProcessEnv32 proc(arena);
    obs::recomp::teb32::ThreadEnv32 main_thread{};

    const std::uint32_t stack_region = arena.alloc_region(1024U * 1024U, &err);
    const std::uint32_t stack_top = stack_region + 1024U * 1024U - 0x1000U;
    if (!proc.init(0x00400000U, &err) || !proc.create_thread(stack_top, stack_region, main_thread, &err)) {
        std::fprintf(stderr, "ERROR: teb32 init: %s\n", err.c_str());
        return 1;
    }

    // Load all 3 PE32 images into GuestArena.
    struct Spec { const char* tag; const char* file; std::uint32_t base; };
    const Spec specs[] = {
        {"bb", "BattleBrothers.exe", 0x00400000U},
        {"msvcp140", "msvcp140.dll", 0x10000000U},
        {"vcruntime140", "vcruntime140.dll", 0x10100000U},
    };
    std::vector<LoadedPe> pes(3);
    std::unordered_map<std::string, LoadedPe*> pe_by_dll;

    for (std::size_t i = 0; i < 3U; ++i) {
        auto& lp = pes[i];
        lp.tag = specs[i].tag;
        lp.base = specs[i].base;
        std::vector<std::uint8_t> raw;
        const std::string full = win32_dir + "/" + specs[i].file;
        if (!read_file(full, raw)) {
            std::fprintf(stderr, "ERROR: cannot read %s\n", full.c_str());
            return 1;
        }
        if (!obs::recomp::parse_pe32(raw.data(), raw.size(), lp.img, &err) ||
            !obs::recomp::validate_unencrypted_pe32(raw.data(), raw.size(), lp.img, &err) ||
            !obs::recomp::map_pe32_image(raw.data(), raw.size(), lp.img, lp.base, lp.mapped, &err)) {
            std::fprintf(stderr, "ERROR: %s: %s\n", full.c_str(), err.c_str());
            return 2;
        }
        if (!arena.commit_range(lp.base, lp.mapped.size(), &err)) {
            std::fprintf(stderr, "ERROR: commit %s: %s\n", full.c_str(), err.c_str());
            return 1;
        }
        lp.content_hash = obs::recomp::content_hash64(raw.data(), raw.size());
        std::memcpy(arena.guest_ptr(lp.base), lp.mapped.data(), lp.mapped.size());
        if (lp.img.dirs[9].rva != 0U) {
            std::vector<obs::recomp::GuestAddr> tls_cbs;
            if (!proc.attach_pe_tls(main_thread.teb_va, lp.base + lp.img.dirs[9].rva, &tls_cbs, &err)) {
                std::fprintf(stderr, "ERROR: attach_pe_tls %s: %s\n", full.c_str(), err.c_str());
                return 1;
            }
        }
        for (const auto& exp : lp.img.exports) {
            if (exp.rva != 0U) {
                lp.exports_by_name[exp.name] = lp.base + exp.rva;
                lp.exports_by_ord[exp.ordinal] = lp.base + exp.rva;
            }
        }
        pe_by_dll[lower_str(specs[i].file)] = &lp;
        std::printf("[load] %-18s @ 0x%08x (%zu KiB, %zu exports)\n", specs[i].file, lp.base,
                    lp.mapped.size() / 1024U, lp.img.exports.size());
    }

    obs::graphics::Gles32Backend gles;
    if (real_gl) {
        if (!gles.init(1920U, 1080U, 1.0f, nullptr, &err)) {
            std::fprintf(stderr, "WARN: --real-gl init failed (%s); falling back to headless stubs\n", err.c_str());
            real_gl = false;
        }
    }
    obs::recomp::shim::OpenGl32Shim gl_shim(rt, heap, gles);
    obs::audio::StereoMixer audio_mixer;
    obs::recomp::CouiAssetArchive sounds;  // the game ends if it cannot load one
    (void)sounds.mount(install_dir);
    obs::recomp::shim::IrrKlangShim irrklang(rt, heap, audio_mixer);
    irrklang.load_audio_file = [&sounds](const std::string& path, std::vector<std::uint8_t>& out) {
        return sounds.read_asset(path, out);
    };
    irrklang.read_start = [&sounds](const std::string& path, std::size_t want, std::vector<std::uint8_t>& out) {
        return sounds.read_start(path, want, out);
    };
    obs::recomp::shim::CoherentUigtShim coherent(rt, heap);
    coherent.auto_fire_registration_finished = calls_path.empty();  // a replay registers its screens first
    coherent.on_load_url = [](const std::string& url) {
        std::printf("[coherent] LoadURL: %s\n", url.c_str());
        std::fflush(stdout);
    };
    coherent.on_bind_call = [](const std::string& name, obs::recomp::GuestAddr h) {
        std::printf("[coherent] BindCall('%s', handler=0x%08x)\n", name.c_str(), h);
        std::fflush(stdout);
    };
    coherent.on_trigger_event = [](const std::string& name, const std::string& args) {
        std::printf("[coherent] TriggerEvent('%s', %s)\n", name.c_str(), args.c_str());
        std::fflush(stdout);
    };

    // `--calls <file>`: plays back what the page asked the game for, to measure a campaign start without
    // a page. One call per line: milliseconds after the previous one was answered, name, JSON arguments.
    struct PageCall {
        std::chrono::milliseconds after{0};
        std::string name;
        std::string args;
    };
    std::vector<PageCall> page_calls;
    if (!calls_path.empty()) {
        std::ifstream in(calls_path);
        for (std::string line; std::getline(in, line);) {
            std::istringstream fields(line);
            long ms = 0;
            PageCall call;
            if (!(fields >> ms >> call.name)) continue;
            call.after = std::chrono::milliseconds(ms);
            std::getline(fields >> std::ws, call.args);
            page_calls.push_back(std::move(call));
        }
        std::printf("[calls] %zu calls from %s\n", page_calls.size(), calls_path.c_str());
    }
    std::size_t next_page_call = 0U;
    std::size_t answered_page_calls = 0U;
    const auto page_start = std::chrono::steady_clock::now();
    auto last_answer = page_start;
    coherent.on_resolve_call = [&](int, const std::string&) {
        ++answered_page_calls;
        last_answer = std::chrono::steady_clock::now();
    };
    coherent.on_advance = [&] {
        const auto now = std::chrono::steady_clock::now();
        if (next_page_call == page_calls.size() || answered_page_calls != next_page_call ||
            now - last_answer < page_calls[next_page_call].after) {
            return;
        }
        const PageCall& call = page_calls[next_page_call++];
        std::printf("[calls] %.1f s: %s %.60s\n", std::chrono::duration<double>(now - page_start).count(),
                    call.name.c_str(), call.args.c_str());
        std::fflush(stdout);
        coherent.enqueue_js_call(static_cast<int>(next_page_call), call.name, call.args);
    };

    // Configure Win32 & UCRT shims.
    obs::recomp::shim::Win32Config wcfg{};
    wcfg.install_host_dir = install_dir;
    wcfg.user_docs_host_dir = cache_dir + "/user_docs";
    wcfg.display_width = real_gl ? gles.metrics().logical_width : 1920U;
    wcfg.display_height = real_gl ? gles.metrics().logical_height : 1080U;
    wcfg.main_image_base = pes[0].base;
    wcfg.trace_imports = trace_imports;

    obs::recomp::shim::Win32Shim win32(rt, heap, proc, wcfg);
    std::size_t presented_frames = 0U;
    std::function<void(std::string)> on_stop_fn;
    if (real_gl) {
        win32.on_swap_buffers = [&]() {
            const std::size_t next_frame = presented_frames + 1U;
            if (!dump_frame_path.empty() &&
                ((max_frames > 0U && next_frame == max_frames) ||
                 (max_frames == 0U && next_frame == 1U))) {
#if defined(OBS_HAS_GLES32)
                const std::uint32_t w = gles.metrics().physical_width;
                const std::uint32_t h = gles.metrics().physical_height;
                std::vector<std::uint8_t> rgba(static_cast<std::size_t>(w) * h * 4U);
                GLint prev_fbo = 0;
                glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prev_fbo);
                glBindFramebuffer(GL_FRAMEBUFFER, 0);
                glFinish();
                glReadPixels(0, 0, static_cast<GLsizei>(w), static_cast<GLsizei>(h),
                             GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
                glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prev_fbo));
                std::size_t non_black = 0U;
                for (std::size_t i = 0; i < rgba.size(); i += 4U) {
                    if (rgba[i] > 2U || rgba[i + 1U] > 2U || rgba[i + 2U] > 2U) ++non_black;
                }
                std::ofstream ppm(dump_frame_path, std::ios::binary);
                if (ppm) {
                    ppm << "P6\n" << w << " " << h << "\n255\n";
                    for (std::uint32_t y = 0; y < h; ++y) {
                        const std::uint32_t src_y = h - 1U - y;
                        const std::uint8_t* row = rgba.data() + static_cast<std::size_t>(src_y) * w * 4U;
                        for (std::uint32_t x = 0; x < w; ++x) {
                            ppm.put(static_cast<char>(row[x * 4U + 0U]));
                            ppm.put(static_cast<char>(row[x * 4U + 1U]));
                            ppm.put(static_cast<char>(row[x * 4U + 2U]));
                        }
                    }
                    std::printf("[frame] Dumped %ux%u frame #%zu to %s (non_black_pixels=%zu / %u, draw_calls=%zu)\n",
                                w, h, next_frame, dump_frame_path.c_str(), non_black, w * h, gl_shim.draw_call_count());
                    std::fflush(stdout);
                }
#endif
            }
            const bool ok = gles.swap_buffers();
            presented_frames = next_frame;
            if (presented_frames == 1U || (presented_frames % 10U) == 0U ||
                (max_frames > 0U && presented_frames == max_frames)) {
                std::printf("[frame] SwapBuffers #%zu (draw_calls=%zu, shaders=%zu)\n",
                            presented_frames, gl_shim.draw_call_count(), gl_shim.shaders_translated());
                std::fflush(stdout);
            }
            if (max_frames > 0U && presented_frames >= max_frames && on_stop_fn) {
                on_stop_fn("Reached --max-frames=" + std::to_string(max_frames));
            }
            return ok;
        };
        win32.on_gl_get_proc = [&](const std::string& fn) { return gl_shim.resolve_proc(fn); };
    }
    win32.module_bases["opengl32.dll"] = 0x70010000U;
    win32.module_bases["battlebrothers.exe"] = pes[0].base;
    win32.module_bases["msvcp140.dll"] = pes[1].base;
    win32.module_bases["vcruntime140.dll"] = pes[2].base;

    obs::recomp::shim::Ucrt32Shim ucrt(rt, heap);
    ucrt.map_path = [&](const std::string& p) { return win32.map_win32_path(p); };
    ucrt.on_spawn_thread = [&](obs::recomp::GuestAddr start_va, obs::recomp::GuestAddr arg_va, std::uint32_t* tid_out) {
        return win32.spawn_guest_thread(start_va, arg_va, tid_out);
    };

    // Wire EVERY IAT slot across all 3 binaries.
    std::size_t bound_cross = 0U, bound_ucrt = 0U, bound_win32 = 0U, unbound = 0U;
    for (auto& lp : pes) {
        for (const auto& imp : lp.img.imports) {
            const std::uint32_t slot_va = lp.base + imp.iat_rva;
            const std::string dl = lower_str(imp.dll);
            if (auto pit = pe_by_dll.find(dl); pit != pe_by_dll.end()) {
                LoadedPe* target_pe = pit->second;
                std::uint32_t target_va = 0U;
                if (imp.by_ordinal) {
                    if (auto oit = target_pe->exports_by_ord.find(imp.ordinal); oit != target_pe->exports_by_ord.end())
                        target_va = oit->second;
                } else {
                    if (auto nit = target_pe->exports_by_name.find(imp.name); nit != target_pe->exports_by_name.end())
                        target_va = nit->second;
                }
                if (target_va != 0U) {
                    arena.write<std::uint32_t>(slot_va, target_va);
                    rt.register_import(slot_va, [&rt, target_va](obs::recomp::CpuState& s, obs::recomp::GuestArena&) {
                        rt.hooks()->dispatch(&s, target_va);
                    }, /*patch_iat=*/false);
                    ++bound_cross;
                    continue;
                }
            }
            if (dl.rfind("api-ms-win-crt-", 0) == 0 || dl == "ucrtbase.dll") {
                if (ucrt.bind(slot_va, imp.name)) {
                    ++bound_ucrt;
                    continue;
                }
            } else if (dl == "coherentuigt.dll" && coherent.bind_iat(slot_va, imp.name)) {
                ++bound_win32;
                continue;
            } else if (dl == "irrklang.dll" && irrklang.bind_iat(slot_va, imp.name)) {
                ++bound_win32;
                continue;
            } else if (real_gl && dl == "opengl32.dll" && gl_shim.bind_iat(slot_va, imp.name)) {
                ++bound_win32;
                continue;
            } else if (win32.bind(slot_va, imp.dll, imp.name)) {
                ++bound_win32;
                continue;
            }
            std::fprintf(stderr, "UNBOUND IMPORT: %s -> %s!%s (slot 0x%08x)\n",
                         lp.tag.c_str(), imp.dll.c_str(), imp.name.c_str(), slot_va);
            ++unbound;
        }
    }
    std::printf("[imports] cross-DLL=%zu | UCRT=%zu | Win32/GL/UI/Audio=%zu | UNBOUND=%zu\n",
                bound_cross, bound_ucrt, bound_win32, unbound);
    if (unbound != 0U) {
        return 3;
    }

    // Compile / load cached `.so` batches for all 3 binaries.
    std::vector<std::unique_ptr<obs::recomp::LoadedCode>> loaded_batches;
    constexpr std::size_t kBatchSize = 512U;

    obs::recomp::native_crt::install(rt, pes[2].exports_by_name);

    // Whether any function of the three images reads flags across a call. Only needed to translate.
    // For the GOG 1.5.1.8 files every hit was looked at: tables mistaken for code, `pushfd` in crash
    // reports, and `_chkesp`, which only debug builds call. 1.5.2.3 has the same hits: its code differs in
    // data addresses and one constant. Other files must have no hit at all.
    constexpr std::array<std::uint64_t, 2> kReviewedFlagReaders = {0x6FF61319CBFBE18AULL,   // 1.5.1.8
                                                                   0xFF39149CB9B75B92ULL};  // 1.5.2.3
    int flags_private = -1;
    const auto private_flags = [&]() {
        if (flags_private >= 0) return flags_private != 0;
        std::size_t crossing = 0U;
        std::uint64_t fingerprint = 0xCBF29CE484222325ULL;
        const auto mix = [&fingerprint](std::uint64_t v) { fingerprint = (fingerprint ^ v) * 0x100000001B3ULL; };
        for (auto& lp : pes) {
            mix(lp.content_hash);
            auto [tlo, thi] = obs::recomp::text_range32(lp.img, lp.base);
            obs::recomp::ImageView32 view(lp.mapped.data(), lp.base, lp.mapped.size(), tlo, thi);
            std::set<std::uint32_t> interior;
            const auto entries = obs::recomp::collect_function_entries32(view, lp.img, lp.base, &interior);
            std::set<std::uint32_t> all = entries;
            all.insert(interior.begin(), interior.end());
            obs::recomp::Discoverer32 disc(view);
            for (const std::uint32_t va : all) {
                if (!obs::recomp::flags_cross_calls(disc.discover(va, entries))) continue;
                ++crossing;
                mix(va);
            }
        }
        flags_private = crossing == 0U || std::find(kReviewedFlagReaders.begin(), kReviewedFlagReaders.end(),
                                                      fingerprint) != kReviewedFlagReaders.end()
                            ? 1
                            : 0;
        std::printf("[flags] %zu possible reader(s) across calls, fingerprint 0x%016llx: %s\n", crossing,
                    static_cast<unsigned long long>(fingerprint),
                    flags_private != 0 ? "flags stay private" : "not reviewed, flags are stored at calls");
        std::fflush(stdout);
        return flags_private != 0;
    };

    for (auto& lp : pes) {
        const std::string done_marker =
            cache_dir + "/batch_" + lp.tag + "_O" + std::to_string(opt_level) + ".done";
        // What the cached modules were built from. Modules with any other key are rebuilt.
        const std::string batch_prefix = "batch_" + lp.tag + "_O" + std::to_string(opt_level);
        const std::string key_path = cache_dir + "/" + batch_prefix + ".buildkey";
        const std::string key = std::to_string(lp.content_hash) + " abi" +
                                std::to_string(obs::recomp::kTranslationAbi) + " translator" +
                                std::to_string(obs::recomp::kTranslatorVersion) + (target_arm64 ? " arm64" : " host");
        std::string cached_key;
        if (std::ifstream kf(key_path); kf) std::getline(kf, cached_key);
        if (cached_key != key) {
            for (const auto& e : std::filesystem::directory_iterator(cache_dir)) {
                const std::string n = e.path().filename().string();
                if (n == batch_prefix + ".done" || (n.rfind(batch_prefix + "_", 0) == 0 && e.path().extension() == ".so")) {
                    std::filesystem::remove(e.path());
                }
            }
            std::ofstream(key_path) << key << "\n";
        }
        if (std::filesystem::exists(done_marker)) {
            if (emit_only) {
                std::printf("[cache] %s: already emitted (%s)\n", lp.tag.c_str(), done_marker.c_str());
                continue;
            }
            std::size_t bi = 0;
            while (true) {
                const std::string so_path =
                    cache_dir + "/batch_" + lp.tag + "_O" + std::to_string(opt_level) + "_" + std::to_string(bi) + ".so";
                if (!std::filesystem::exists(so_path)) break;
                auto lc = std::make_unique<obs::recomp::LoadedCode>();
                if (!lc->load_file(so_path, &err)) {
                    std::fprintf(stderr, "ERROR: dlopen %s: %s\n", so_path.c_str(), err.c_str());
                    return 4;
                }
                const auto* tbl = static_cast<const obs::recomp::FnRow*>(lc->symbol("obs_fn_table"));
                const auto* cnt = static_cast<const std::uint64_t*>(lc->symbol("obs_fn_table_count"));
                if (tbl != nullptr && cnt != nullptr) {
                    rt.add_table(tbl, static_cast<std::size_t>(*cnt));
                }
                add_links(rt, *lc);
                loaded_batches.push_back(std::move(lc));
                ++bi;
            }
            std::printf("[cache] %s: loaded %zu cached batch(es)\n", lp.tag.c_str(), bi);
            continue;
        }
        auto [tlo, thi] = obs::recomp::text_range32(lp.img, lp.base);
        obs::recomp::ImageView32 view(lp.mapped.data(), lp.base, lp.mapped.size(), tlo, thi);
        std::set<std::uint32_t> interior;
        lp.entries = obs::recomp::collect_function_entries32(view, lp.img, lp.base, &interior);
        std::vector<std::uint32_t> entry_vec(lp.entries.begin(), lp.entries.end());
        entry_vec.insert(entry_vec.end(), interior.begin(), interior.end());
        std::sort(entry_vec.begin(), entry_vec.end());
        const std::size_t num_batches = (entry_vec.size() + kBatchSize - 1U) / kBatchSize;
        std::printf("[compile] %s: %zu functions (%zu address-taken inside others) in %zu batch(es) (opt=O%d)\n",
                    lp.tag.c_str(), entry_vec.size(), interior.size(), num_batches, opt_level);
        std::fflush(stdout);

        obs::recomp::ImageInfo32 info{};
        info.base = lp.base;
        info.content_hash = lp.content_hash;
        info.iat_begin = lp.base + lp.img.dirs[12].rva;
        info.iat_end = info.iat_begin + lp.img.dirs[12].size;
        info.fast_nan = true;
        info.private_flags = private_flags();
        if (obs::recomp::known_game(lp.content_hash)) {
            // The Squirrel script engine, from the values that it counts the users of. Only one thread at a time runs scripts: a worker does while a save
            // loads, and the main thread waits for it (0x51eab0) on a flag. The flag and the locks are read and
            // written by code outside this range, which keeps x86's order and so hands over all of the engine's memory.
            info.replaceable.push_back(obs::recomp::kFindArchiveEntry);
            info.single_thread.emplace_back(lp.content_hash == obs::recomp::kGame1523 ? 0x005845B0U : 0x005857D0U, 0x005AC440U);
        }

        obs::recomp::Discoverer32 disc(view);
#if !defined(_WIN32)
        // Batches do not depend on each other: with `--jobs`, each child translates every n-th one
        // and the loop below then only finds finished files.
        std::vector<pid_t> children;
        std::size_t share = 0U;
        bool child = false;
        for (std::size_t j = 0U; jobs > 1U && j < jobs && !child; ++j) {
            const pid_t pid = ::fork();
            if (pid == 0) {
                child = true;
                share = j;
            } else if (pid > 0) {
                children.push_back(pid);
            }
        }
        if (!child) {
            bool failed = false;
            for (const pid_t pid : children) {
                int status = 0;
                failed |= ::waitpid(pid, &status, 0) != pid || !WIFEXITED(status) || WEXITSTATUS(status) != 0;
            }
            if (failed) std::fprintf(stderr, "WARN: a translation job stopped early; finishing its files here\n");
        }
#else
        constexpr std::size_t share = 0U;
        constexpr bool child = false;
#endif
        for (std::size_t bi = 0; bi < num_batches; ++bi) {
            if (child && bi % jobs != share) continue;
            const std::string so_path =
                cache_dir + "/batch_" + lp.tag + "_O" + std::to_string(opt_level) + "_" + std::to_string(bi) + ".so";
            if (!std::filesystem::exists(so_path)) {
                const std::size_t b0 = bi * kBatchSize;
                const std::size_t b1 = std::min(b0 + kBatchSize, entry_vec.size());
                std::vector<std::uint32_t> slice(entry_vec.begin() + static_cast<std::ptrdiff_t>(b0),
                                                 entry_vec.begin() + static_cast<std::ptrdiff_t>(b1));
                obs::recomp::Pe32Translator tr(info);
                tr.set_batch(static_cast<std::uint32_t>(bi), static_cast<std::uint32_t>(num_batches));
                tr.declare(slice);
                for (const std::uint32_t va : slice) {
                    const auto fn = disc.discover(va, lp.entries);
                    (void)tr.lift(fn);
                }
                // Each of them stops the game when it is reached, so whoever prepares it should know.
                for (const auto& [what, times] : tr.report().unsupported) {
                    std::fprintf(stderr, "WARN: %s part %zu: %zu instruction(s) not translated: %s\n", lp.tag.c_str(),
                                 bi, times, what.c_str());
                }
                std::vector<char> obj;
                if (!tr.emit_object(opt_level, obj, nullptr, &err)) {
                    std::fprintf(stderr, "ERROR: emit_object %s batch %zu: %s\n", lp.tag.c_str(), bi, err.c_str());
                    return 4;
                }
                const std::string obj_path = so_path + ".o";
                if (!write_file(obj_path, obj)) return 4;
                std::string link_log;
                const std::string tmp_so = so_path + ".tmp";  // an interrupted run must not leave half a module
                if (!obs::recomp::link_shared_object({obj_path}, tmp_so, &link_log)) {
                    std::fprintf(stderr, "ERROR: lld %s batch %zu: %s\n", lp.tag.c_str(), bi, link_log.c_str());
                    return 4;
                }
#if !defined(_WIN32)
                // On disk before it gets its name: a sudden shutdown must not leave a damaged file.
                if (const int fd = ::open(tmp_so.c_str(), O_RDONLY); fd >= 0) {
                    const bool synced = ::fsync(fd) == 0;
                    ::close(fd);
                    if (!synced) return 4;
                }
#endif
                std::filesystem::rename(tmp_so, so_path);
                std::filesystem::remove(obj_path);
            }
            if (emit_only || child) {
                continue;
            }
            auto lc = std::make_unique<obs::recomp::LoadedCode>();
            if (!lc->load_file(so_path, &err)) {
                std::fprintf(stderr, "ERROR: dlopen %s: %s\n", so_path.c_str(), err.c_str());
                return 4;
            }
            const auto* tbl = static_cast<const obs::recomp::FnRow*>(lc->symbol("obs_fn_table"));
            const auto* cnt = static_cast<const std::uint64_t*>(lc->symbol("obs_fn_table_count"));
            if (tbl != nullptr && cnt != nullptr) {
                rt.add_table(tbl, static_cast<std::size_t>(*cnt));
            }
            add_links(rt, *lc);
            loaded_batches.push_back(std::move(lc));
        }
#if !defined(_WIN32)
        if (child) ::_exit(0);
#endif
        std::ofstream(done_marker) << "ok\n";
    }
    if (emit_only) {
        std::printf("[emit-only] Finished emitting all batches to %s\n", cache_dir.c_str());
        std::fflush(stdout);
        return 0;
    }
    std::printf("[runtime] registered %zu translated functions across 3 images\n", rt.function_count());
    std::fflush(stdout);

    std::printf("[native] archive search: %s\n", obs::recomp::native_archive::install(rt, arena) ? "native" : "translated");
    std::printf("[native] PNG loader: %s\n", obs::recomp::native_image::install(rt, arena, heap) ? "native" : "translated");
    rt.link();

    // Install milestone stop & diagnostic fault handler (uses setjmp/longjmp on the main thread
    // to safely unwind out of `extern "C"` hooks without crossing noexcept boundaries).
    bool reached_wgl = false;
    std::jmp_buf stop_jmp{};
    std::string stop_reason;
    const std::thread::id main_tid = std::this_thread::get_id();
    obs::recomp::CpuState cpu{};
    cpu.arena_base = arena.base_address();
    cpu.hooks = rt.hooks();
    cpu.teb = main_thread.teb_va;
    cpu.gpr[4] = stack_top;

    auto stop_now = [&](std::string msg) {
        if (std::this_thread::get_id() != main_tid) {
            std::fprintf(stderr, "[worker STOP] %s\n", msg.c_str());
            std::fflush(stderr);
            std::_Exit(1);
        }
        stop_reason = std::move(msg);
        std::longjmp(stop_jmp, 1);
    };
    on_stop_fn = stop_now;

    auto on_wgl = [&]() {
        reached_wgl = true;
        if (!past_wgl) {
            stop_now("M2 GATE REACHED: wglCreateContext invoked!");
        }
    };
    win32.on_wgl_create_context = on_wgl;
    gl_shim.on_wgl_create_context = on_wgl;
    ucrt.on_exit = [&](int code, const std::string& callers) {
        stop_now("Guest exited with code " + std::to_string(code) + (callers.empty() ? "" : " from " + callers));
    };
    rt.on_fault = [&](const obs::recomp::Fault& f) {
        char msg[512];
        std::snprintf(msg, sizeof(msg),
                      "FAULT: %s at 0x%08x (eip=0x%08x) %s\n"
                      "  EAX=%08x ECX=%08x EDX=%08x EBX=%08x ESP=%08x EBP=%08x ESI=%08x EDI=%08x",
                      obs::recomp::fault_name(f.kind), f.va, f.eip, f.what.c_str(),
                      cpu.gpr[0], cpu.gpr[1], cpu.gpr[2], cpu.gpr[3],
                      cpu.gpr[4], cpu.gpr[5], cpu.gpr[6], cpu.gpr[7]);
        std::string full = msg;
        if (cpu.gpr[4] >= 0x10000U && cpu.gpr[4] < 0xFFFF0000U) {
            full += "\n  STACK:";
            for (std::uint32_t i = 0; i < 12U; ++i) {
                char buf[32];
                std::snprintf(buf, sizeof(buf), " [%u]=%08x", i,
                              arena.read<std::uint32_t>(cpu.gpr[4] + i * 4U));
                full += buf;
            }
        }
        stop_now(std::move(full));
    };

    auto call_stdcall3 = [&](std::uint32_t fn_va, std::uint32_t a0, std::uint32_t a1, std::uint32_t a2) {
        if (rt.find(fn_va) == nullptr) return;
        cpu.gpr[4] -= 4U; arena.write<std::uint32_t>(cpu.gpr[4], a2);
        cpu.gpr[4] -= 4U; arena.write<std::uint32_t>(cpu.gpr[4], a1);
        cpu.gpr[4] -= 4U; arena.write<std::uint32_t>(cpu.gpr[4], a0);
        cpu.gpr[4] -= 4U; arena.write<std::uint32_t>(cpu.gpr[4], 0x0040DEADU);
        (void)rt.run_guest(cpu, fn_va, 0x0040DEADU);
    };

    if (setjmp(stop_jmp) == 0) {
        std::printf("[boot] 1/3 vcruntime140.dll DllMain (0x%08x)...\n", pes[2].base + pes[2].img.entry_rva);
        std::fflush(stdout);
        call_stdcall3(pes[2].base + pes[2].img.entry_rva, pes[2].base, 1U, 0U);

        std::printf("[boot] 2/3 msvcp140.dll DllMain (0x%08x)...\n", pes[1].base + pes[1].img.entry_rva);
        std::fflush(stdout);
        call_stdcall3(pes[1].base + pes[1].img.entry_rva, pes[1].base, 1U, 0U);

        std::printf("[boot] 3/3 BattleBrothers.exe Entry (0x%08x)...\n", pes[0].base + pes[0].img.entry_rva);
        std::fflush(stdout);
        cpu.gpr[4] -= 4U;
        arena.write<std::uint32_t>(cpu.gpr[4], 0x0040DEADU);
        const std::uint32_t ep = pes[0].base + pes[0].img.entry_rva;
        (void)rt.run_guest(cpu, ep, 0x0040DEADU);
    } else {
        std::printf("[boot] STOP: %s\n", stop_reason.c_str());
    }

    std::printf("[summary] opened_files=%zu | CreateWindow=%zu | wglCreateContext=%zu | frames=%zu | draw_calls=%zu | shaders=%zu | coherent_binds=%zu | coherent_events=%zu\n",
                win32.opened_files, win32.create_window_count,
                win32.wgl_create_count + gl_shim.wgl_create_count(), presented_frames,
                gl_shim.draw_call_count(), gl_shim.shaders_translated(),
                coherent.bound_handlers().size(), coherent.triggered_events().size());
    for (std::size_t i = 0; i < win32.opened_files_log.size() && i < 20U; ++i) {
        std::printf("  file[%zu]: %s\n", i, win32.opened_files_log[i].c_str());
    }
    std::fflush(stdout);
    std::fflush(stderr);
    // Avoid racing detached guest worker threads against `dlclose` of `loaded_batches`.
    std::_Exit(reached_wgl ? 0 : 1);
}
